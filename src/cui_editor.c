/* Code editor: editable, highlighted code for tool builders (shader editors,
 * script consoles, config files). It runs on the text fields' engine
 * (cui_textedit.c: caret, insertion, word motion) and the code block's
 * highlighter (cui_code.c). Lines sit on a monospace grid, and only the lines
 * in view are tokenized and drawn; the line index and the caches are patched
 * by each edit (see "big texts" below), so files of a hundred megabytes stay
 * fast. Long lines scroll sideways, or with `.wrap` break into
 * visual rows at the view width (see "soft wrapping" below). */
#include "cui_internal.h"

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#define CUI__ED_SSE2 1
#endif
#if defined(_MSC_VER)
#include <intrin.h>   /* _InterlockedExchangeAdd */
#endif
#if defined(_WIN32)
#include <process.h>  /* _beginthread: jobs on another thread (see "work on another thread") */
#elif !defined(__wasm__) || defined(__EMSCRIPTEN_PTHREADS__)
#include <pthread.h>
#define CUI__ED_PTHREADS 1
#endif

/* the scans are shared with the documents (cui_textdoc.c) */
#define cui__ed_find_byte cui__find_byte
#define cui__ed_count_byte cui__count_byte
#define cui__ed_fill_nl cui__fill_nl

#define CUI__ED_SALT  0xED17C0DEu
#define CUI__ED_BAR   12.0f     /* scrollbar zones along the right and bottom edges */
#define CUI__ED_INSET 6.0f      /* above the first line and below the last */
#define CUI__ED_GAP   8.0f      /* between the gutter and the code */
#define CUI__ED_LANE_X 10.0f    /* the glyph lane: after the change marks, this far from the left */
#define CUI__ED_LANE  16.0f     /* and this wide */

/* Big texts: nothing below reads the whole text in a frame where nothing changed. The line
 * index, the wrap counts and the line states are kept across frames, and each edit patches
 * them where it happened (cui__ed_splice). They are made again from the whole text only
 * when the text changed outside the editor: the app's `.revision` says so, or without one a
 * hash of the text taken each frame does. */

/* Splices from another editor kept one by one until the next frame; more join the last. */
#define CUI__ED_SPLICES 16

/* An edit of more lines than this gets its wrap counts the way a new text does: a guess for
 * every line, counted when in view, in one pass. */
#define CUI__ED_BIG_LINES 4096

/* The line index: ls[i] is the byte line i starts at, ls[nl] = len + 1. */
typedef struct {
    int *ls; int cap;
    int nl, len, maxlen;        /* lines, bytes, the longest line in bytes */
    uint64_t hash;              /* of the text, while the app gives no revision */
    int rev;                    /* the app's revision it is for */
    bool ok;
} cui__ed_ix;

/* A number per line, in blocks: an edit that adds or removes lines moves the numbers of one
 * block, not of every line below it, and the sums of the blocks (kept up to date lazily, from
 * the first block that changed) turn a row into a line and back in O(log n). */
#define CUI__SQ_B 1024
typedef struct { int *v; int n, cap; int sum; } cui__sqb;
typedef struct {
    cui__sqb *b; int nb, bcap;
    int *pn, *ps; int pcap;     /* before block i: how many numbers, and their sum */
    int fixed;                  /* pn and ps are right up to block `fixed` */
    int n;
    bool sums;                  /* keep sums (of absolute values) */
} cui__sq;

/* Soft wrapping: how many rows each line takes (and, from the sums, the rows above a line: a
 * scroll offset becomes a line and back). A line that fits the width is one row; a longer one
 * is first guessed from its length (rows < 0, minus the guess) and counted when it comes into
 * view, so opening a big file does not wrap every line. */
typedef struct {
    cui__sq rows;
    int n, key;                 /* lines; columns per row and tab size the counts are for */
    bool ok;
} cui__ed_wc;

/* The state at the start of each line that a line's colors depend on: markdown's (open
 * fence, front matter, HTML comment), or whether a block comment is open. st[0..valid] are
 * right. st[kept0, kept1) were right before the last edits above them, and the lines from
 * kept0 on are the same as then: once the state found for such a line is the one it had,
 * the states down to kept1 are right again, so an edit costs the lines it touched, not the
 * rest of the file. Found on demand, only as far down as the lines in view. */
typedef struct {
    cui__sq st;                 /* the state before line i, and at n the one after the last */
    int n, valid, kept0, kept1;
    const char *lc; int mode; bool bt;   /* the language the states are for */
    bool ok;
    unsigned epoch;             /* counts the times the states started over: a job's result is for one */
    int dirty;                  /* the first line an edit touched since the job for the states began (INT_MAX: none) */
} cui__ed_mc;

/* A very long line's column index (see "very long lines" below): the column at every CUI__ED_LC_STEP bytes of the
 * line [ls, le), cc[0, n) found so far. */
typedef struct { int ls, le; int *cc; int n, cap; unsigned used; } cui__ed_lci;
#define CUI__ED_LC_N 4                /* lines kept */

/* Work on another thread (see "work on another thread" below): the line states after an edit far
 * above the view, and Replace all on a document. */
typedef struct cui__ed_job cui__ed_job;

/* Undo: each edit keeps the bytes it removed and the bytes it put in (not a copy of the
 * text); edits of the same group undo together. */
typedef struct {
    int at, del_n, ins_n;       /* the bytes [at, at + del_n) became [at, at + ins_n) */
    char *data;                 /* the removed bytes, then the inserted ones */
    char *ins;                  /* or, for a big edit: the inserted bytes apart (the caller's own copy, kept as it is), and data holds only the removed ones */
    int caret, group;           /* the caret before the edit */
} cui__ed_rec;
typedef struct {
    cui__ed_rec *r; int n, cap, pos;   /* records [0, pos) are applied, [pos, n) can be redone */
    int group;                  /* the last group's number */
    size_t bytes;               /* held by the records */
} cui__ed_hist;

/* The find bar's match count, kept between frames: the text in blocks of whole lines, each with
 * its matches (-1: not counted yet). An edit marks the blocks it touched and moves the others;
 * blocks are counted a few megabytes a frame, so a big text never stalls a frame and the count
 * catches up within a few. */
typedef struct { int end, count; } cui__ed_fb;   /* a block: bytes up to end (from the end of the one before) */
typedef struct {
    char q[128]; bool cs, word, rx, on;   /* what the counts are for */
    cui__ed_fb *b; int n, cap;
    int total; bool done;
    unsigned ver;               /* changes with the blocks: the index below is for one */
    unsigned iver; int is0, is1, index; bool ion;
} cui__ed_fc;

typedef struct {
    cui_edit_state ed;          /* first: caret, anchor and undo history, as in every text field */
    double sy;                  /* scroll, points */
    double sx;                  /* (a double: a line of tens of millions of columns scrolls by the pixel) */
    int pref_col;               /* column kept by up and down, -1 none */
    int drag, drag_a, drag_b;   /* pointer drag unit (1 char, 2 word, 3 line) and the unit pressed */
    int bar_drag;               /* scrollbar thumb held: 1 vertical, 2 horizontal */
    float bar_grab, bar_t;
    double last_activity;
    int mode;                   /* bar: 0 none, 1 find, 2 go to line */
    char query[128], repl[128], go[24];
    bool rep_show;              /* the bar shows the replace row */
    bool f_case, f_word, f_rx;  /* find: match case, whole word, regular expression */
    bool tab_free;              /* Esc released Tab: the next one moves focus */
    bool bar_focus;             /* give the bar's field focus this frame */
    bool pend_sel, pend_goto, pend_find, init;
    int pend_a, pend_c, pend_line, pend_col;
    bool pend_edit;             /* cui_code_editor_edit: replace [pend_es, pend_ee) with pend_text, then select */
    int pend_es, pend_ee, pend_sa, pend_sc;
    char *pend_text; int pend_n, pend_nl; bool pend_cr;   /* its length, line breaks, and whether it has carriage returns */
    int *pend_lb;               /* on a document, a big text's line breaks (offsets), found as it was copied: the document reads it no more */
    cui_text_prepared *pend_prep;   /* or cui_code_editor_edit_prepared's text, made ready on the app's worker */
    float focus_t;
    cui__ed_wc *wc;             /* wrap cache, only while `.wrap` is on */
    cui__ed_mc *mc;             /* line states, for the languages with a state (markdown, yaml, xml...) and those with block comments */
    struct cui__edm *mcur;      /* the other cursors, only with `.multi_cursor` (cui_editor_multi.h) */
    int aff_pos;                /* a caret at this byte, on a row boundary, shows at the end of the row above (End, a click past the end) */
    cui__ed_ix ix;
    cui__ed_hist hist;
    bool ugroup, ugroup_on;     /* cui_code_editor_undo_group: a group is open; its first edit has been made */
    unsigned gen;              /* counts changes to the text: the bracket pair below is for one */
    unsigned br_gen; int br_at, br_a, br_b;
    bool br_ok;
    bool sp_on;                 /* cui_code_editor_splice: bytes [sp_a, sp_b0) of the text this index is for are now [sp_a, sp_b1); applied on the next frame */
    int sp_a, sp_b0, sp_b1;
    int sp[CUI__ED_SPLICES][3], sp_n;   /* the same splices one by one, in order (past the last one join), to move the caret and the undo steps exactly */
    float lh_seen;              /* the line height last frame: a splice above the view keeps the lines in view where they are */
    cui__ed_fc fc;
    cui_text_doc *doc;          /* with `.doc`: the document the caches are for, its revision they are at, and the */
    unsigned doc_seen, doc_mine; /* revision after this editor's own last edit (typing on joins its undo step only then) */
    unsigned doc_serial;        /* the document's serial: another document at the same address is another */
    cui__ed_job *sjob;          /* the line states being found on another thread, or NULL */
    cui__ed_job *rjob;          /* Replace all being worked out on another thread, or NULL */
    cui__ed_job *cjob;          /* the find bar's match count of a big document, counted on another thread, or NULL */
    cui__ed_job *fjob;          /* the find bar's search of a big document past what a frame searches, on another thread, or NULL */
    cui__ed_lci lc[CUI__ED_LC_N];   /* very long lines' column indexes */
    unsigned lc_tick;
    float hov_mx, hov_my;       /* where the pointer rests over the text, and since when (the result's hover) */
    double hov_t;
    cui__fold *fold;            /* with .folding: the folded blocks (cui_fold.c; see "folding" below) */
    cui__minimap *mm;              /* with .minimap: its bars (cui_minimap.c) */
    int pend_fold, pend_fold_line;   /* cui_code_editor_fold for the next frame */
} cui__ed_state;

/* The piece of a document read last: q[i] is byte i for i in [cs, ce) (q is biased: it points
 * cs bytes before the piece's first byte, so a line's absolute offsets index it directly). */
typedef struct { const char *q; int cs, ce; } cui__ed_ck;

/* One frame of editing: the caller's buffer and the line index, or a document. */
typedef struct {
    cui_ctx *ui;
    cui__ed_state *st;
    char *buf;
    size_t cap;
    cui_text_doc *doc;          /* doc mode: no buf, ls or cap; text through the accessors below */
    cui__ed_ck *ck;
    int len;
    int *ls, nl, maxlen;        /* line starts (ls[nl] = len + 1), count, longest line in bytes */
    int tab;
    bool use_tabs, ro;
    bool changed, refused, reveal, center;
    bool mjoin;                 /* several cursors: the next edit joins the undo step under way (cui_editor_multi.h) */
    bool wrap;                  /* soft wrapping on; wcols is the row width in columns */
    int wcols;
    int hint_cr, hint_nl;       /* for the next replace of cui_code_editor_edit's text, read while it was copied: 1 no carriage returns, 2 some; line breaks + 1 (0: not known) */
    int *hint_lb;               /* and on a document, where they are (taken by the replace) */
    bool rep_on;                /* this frame's edits as one splice: [rep_a, rep_b0) of the text before them is [rep_a, rep_b1) now */
    int rep_a, rep_b0, rep_b1;
} cui__ed;

/* One more splice, bytes [s, s + r) of the text as it is now becoming i bytes, joined to the
 * splices before it: [*a, *b0) of the text before all of them is [*a, *b1) after. The result is
 * the smallest range that covers them all; outside it the text is the old one, moved. */
static void cui__ed_span_add(bool *on, int *a, int *b0, int *b1, int s, int r, int i) {
    if (!*on) { *on = true; *a = s; *b0 = s + r; *b1 = s + i; return; }
    int lo = CUI_MIN(*a, s), hi = CUI_MAX(*b1, s + r);
    *b0 += hi - *b1;            /* past the covered range the text is the old one, shifted */
    *b1 = hi + i - r;
    *a = lo;
}
static void cui__ed_wrap_splice(cui__ed *E, int la, int lb, int k);
static void cui__ed_wrap_sync(cui__ed *E);
static void cui__ed_job_drop(cui__ed_job **J);
typedef struct cui__ed_q cui__ed_q;
static CUI__COLD void cui__ed_rjob_start(cui__ed *E, const cui__ed_q *Q, const char *with);
static bool cui__ed_cjob_step(cui__ed *E, const cui__ed_q *Q);
static CUI__COLD void cui__ed_fjob_start(cui__ed *E, const cui__ed_q *Q, int from, int dir);
static void cui__ed_fjob_step(cui__ed *E);
static void cui__ed_mc_splice(cui_ctx *ui, cui__ed_mc *mc, int la, int lb, int k);
static void cui__ed_fc_splice(cui__ed_fc *fc, int a, int b0, int b1);
static void cui__ed_lc_splice(cui__ed_state *st, int a, int b0, int b1);
static void cui__ed_lc_clear(cui__ed_state *st);
/* multiple cursors (`.multi_cursor`): cui_editor_multi.h, included at the end of this file */
typedef struct cui__edm cui__edm;
struct cui__edm_pv;
static void cui__edm_spliced(cui__ed_state *st, int a, int b0, int b1, bool whole);   /* [a, b0) became [a, b1); whole: forget them */
static void cui__edm_free(cui_ctx *ui, cui__ed_state *st);
static int cui__edm_count(const cui__ed_state *st);   /* the other cursors */
static void cui__edm_requests(cui__ed_state *st);
static void cui__edm_keys_default(cui_editor_keys *k);
static void cui__edm_paint_sel(cui_ctx *ui, const struct cui__edm_pv *v, const char *s, int als, int ale, int ls, int le, int c0, bool last,
                               int cb, int tab, float cw, float x0, float y, float lh, cui_color col);
static void cui__edm_paint_carets(cui_ctx *ui, const struct cui__edm_pv *v, float x0, float top, double sy, float ty, float fh, int cb,
                                  float cw, float lh, cui_color c, double phase);
static void cui__ed_x_splice(cui__ed *E, int la, int lb, int k);
static void cui__ed_fold_rows(cui__ed *E, bool all);

/* ---- numbers per line, in blocks (cui__sq) ----
 * No block is empty (but the only one), and slots past nb hold no storage. */

static int cui__sq_val(const cui__sq *q, int v) { return q->sums ? abs(v) : 0; }

static void cui__sq_free(cui_ctx *ui, cui__sq *q) {
    for (int i = 0; i < q->nb; i++) cui__free(ui, q->b[i].v);
    cui__free(ui, q->b); cui__free(ui, q->pn); cui__free(ui, q->ps);
    bool sums = q->sums;
    memset(q, 0, sizeof *q);
    q->sums = sums;
}

static void cui__sq_room(cui_ctx *ui, cui__sq *q, int nb) {
    if (nb <= q->bcap) return;
    int nc = CUI_MAX(nb, q->bcap * 2);
    q->b = cui__realloc(ui, q->b, sizeof *q->b * (size_t)nc);
    memset(q->b + q->bcap, 0, sizeof *q->b * (size_t)(nc - q->bcap));
    q->bcap = nc;
}

/* n numbers, all v (INT_MIN: left for the caller to write, block by block) */
static void cui__sq_fill(cui_ctx *ui, cui__sq *q, int n, int v) {
    int nb = CUI_MAX(1, (n + CUI__SQ_B - 1) / CUI__SQ_B);
    cui__sq_room(ui, q, nb);
    for (int i = nb; i < q->nb; i++) { cui__free(ui, q->b[i].v); memset(&q->b[i], 0, sizeof q->b[i]); }
    q->nb = nb;
    for (int i = 0; i < nb; i++) {
        cui__sqb *b = &q->b[i];
        b->n = CUI_MAX(0, CUI_MIN(CUI__SQ_B, n - i * CUI__SQ_B));
        if (b->cap < CUI__SQ_B) { b->v = cui__realloc(ui, b->v, sizeof(int) * CUI__SQ_B); b->cap = CUI__SQ_B; }
        if (v == INT_MIN) { b->sum = 0; continue; }   /* the caller writes them */
        for (int k = 0; k < b->n; k++) b->v[k] = v;
        b->sum = b->n * cui__sq_val(q, v);
    }
    q->n = n; q->fixed = 0;
}

/* the prefix counts and sums, right again from the first block that changed */
static void cui__sq_fix(cui_ctx *ui, cui__sq *q) {
    if (q->pcap < q->nb + 1) {
        q->pcap = q->nb + 16;
        q->pn = cui__realloc(ui, q->pn, sizeof(int) * (size_t)q->pcap);
        q->ps = cui__realloc(ui, q->ps, sizeof(int) * (size_t)q->pcap);
        q->fixed = 0;
    }
    if (q->fixed == 0) { q->pn[0] = 0; q->ps[0] = 0; }
    for (int i = q->fixed; i < q->nb; i++) { q->pn[i + 1] = q->pn[i] + q->b[i].n; q->ps[i + 1] = q->ps[i] + q->b[i].sum; }
    q->fixed = q->nb;
}

/* the block holding number i (i == n: the end of the last block) and the offset there */
static int cui__sq_at(cui_ctx *ui, cui__sq *q, int i, int *off) {
    if (q->nb == 0) cui__sq_fill(ui, q, 0, 0);
    if (q->fixed < q->nb) cui__sq_fix(ui, q);
    int lo = 0, hi = q->nb - 1;
    while (lo < hi) { int m = (lo + hi + 1) / 2; if (q->pn[m] <= i) lo = m; else hi = m - 1; }
    *off = CUI_CLAMP(i - q->pn[lo], 0, q->b[lo].n);
    return lo;
}

static int cui__sq_get(cui_ctx *ui, cui__sq *q, int i) {
    int off, b = cui__sq_at(ui, q, i, &off);
    return off < q->b[b].n ? q->b[b].v[off] : 0;
}

static void cui__sq_set(cui_ctx *ui, cui__sq *q, int i, int v) {
    int off, bi = cui__sq_at(ui, q, i, &off);
    cui__sqb *b = &q->b[bi];
    if (off >= b->n) return;
    int d = cui__sq_val(q, v) - cui__sq_val(q, b->v[off]);
    b->v[off] = v;
    if (d == 0) return;   /* the counts are as they were, and so are the sums: nothing to fix */
    b->sum += d;
    if (q->fixed > bi) q->fixed = bi;
}

/* numbers [i, i + n) to out, block by block */
static void cui__sq_read(cui_ctx *ui, cui__sq *q, int i, int n, int *out) {
    int off, bi = cui__sq_at(ui, q, i, &off);
    for (int k = 0; k < n && bi < q->nb; bi++, off = 0) {
        int take = CUI_MIN(n - k, q->b[bi].n - off);
        memcpy(out + k, q->b[bi].v + off, sizeof(int) * (size_t)take);
        k += take;
    }
}

/* numbers [i, i + n) become v[0, n), block by block (a queue without sums: nothing to fix) */
static void cui__sq_write(cui_ctx *ui, cui__sq *q, int i, int n, const int *v) {
    int off, bi = cui__sq_at(ui, q, i, &off);
    for (int k = 0; k < n && bi < q->nb; bi++, off = 0) {
        int take = CUI_MIN(n - k, q->b[bi].n - off);
        memcpy(q->b[bi].v + off, v + k, sizeof(int) * (size_t)take);
        k += take;
    }
}

/* the sum of numbers [0, i) */
static int cui__sq_prefix(cui_ctx *ui, cui__sq *q, int i) {
    int off, bi = cui__sq_at(ui, q, i, &off);
    int s = q->ps[bi];
    if (q->sums) for (int k = 0; k < off; k++) s += abs(q->b[bi].v[k]);
    return s;
}

static int cui__sq_total(cui_ctx *ui, cui__sq *q) {
    if (q->fixed < q->nb) cui__sq_fix(ui, q);
    return q->ps[q->nb];
}

/* the i whose span of the sums holds s: prefix(i) <= s < prefix(i + 1) (the last one past the total) */
static int cui__sq_find(cui_ctx *ui, cui__sq *q, int s) {
    if (q->fixed < q->nb) cui__sq_fix(ui, q);
    if (q->n <= 0) return 0;
    int lo = 0, hi = q->nb - 1;
    while (lo < hi) { int m = (lo + hi + 1) / 2; if (q->ps[m] <= s) lo = m; else hi = m - 1; }
    int acc = q->ps[lo];
    const cui__sqb *b = &q->b[lo];
    for (int k = 0; k < b->n; k++) {
        acc += abs(b->v[k]);
        if (acc > s) return q->pn[lo] + k;
    }
    return q->n - 1;
}

/* numbers [i, i + del) become ins numbers of value v */
static void cui__sq_splice(cui_ctx *ui, cui__sq *q, int i, int del, int ins, int v) {
    int off, bi = cui__sq_at(ui, q, i, &off);
    q->fixed = CUI_MIN(q->fixed, bi);
    int left = CUI_MIN(del, q->n - i);
    while (left > 0) {   /* remove, block by block */
        cui__sqb *b = &q->b[bi];
        int take = CUI_MIN(left, b->n - off);
        if (q->sums) for (int k = 0; k < take; k++) b->sum -= abs(b->v[off + k]);
        memmove(b->v + off, b->v + off + take, sizeof(int) * (size_t)(b->n - off - take));
        b->n -= take;
        left -= take;
        q->n -= take;
        if (b->n == 0 && q->nb > 1) {   /* an empty block goes */
            cui__free(ui, b->v);
            memmove(q->b + bi, q->b + bi + 1, sizeof *q->b * (size_t)(q->nb - bi - 1));
            q->nb--;
            memset(&q->b[q->nb], 0, sizeof q->b[q->nb]);
            off = 0;
        } else { bi++; off = 0; }
    }
    if (ins <= 0) return;
    bi = cui__sq_at(ui, q, i, &off);
    q->fixed = CUI_MIN(q->fixed, bi);
    cui__sqb *b = &q->b[bi];
    if (b->n + ins <= 2 * CUI__SQ_B) {   /* fits the block */
        if (b->cap < b->n + ins) { b->cap = 2 * CUI__SQ_B; b->v = cui__realloc(ui, b->v, sizeof(int) * (size_t)b->cap); }
        memmove(b->v + off + ins, b->v + off, sizeof(int) * (size_t)(b->n - off));
        for (int k = 0; k < ins; k++) b->v[off + k] = v;
        b->n += ins;
        b->sum += ins * cui__sq_val(q, v);
        q->n += ins;
        return;
    }
    /* the block is cut at off; blocks of the new numbers, then one of its tail, go after it */
    int tail = b->n - off, tsum = 0;
    if (q->sums) for (int k = 0; k < tail; k++) tsum += abs(b->v[off + k]);
    int nins = (ins + CUI__SQ_B - 1) / CUI__SQ_B, nnew = nins + (tail > 0);
    cui__sq_room(ui, q, q->nb + nnew);
    b = &q->b[bi];
    memmove(q->b + bi + 1 + nnew, q->b + bi + 1, sizeof *q->b * (size_t)(q->nb - bi - 1));
    q->nb += nnew;
    for (int k = 0; k < nnew; k++) {
        cui__sqb *nbk = &q->b[bi + 1 + k];
        int cnt = k < nins ? CUI_MIN(CUI__SQ_B, ins - k * CUI__SQ_B) : tail;
        nbk->cap = CUI_MAX(cnt, CUI__SQ_B);
        nbk->v = cui__alloc(ui, sizeof(int) * (size_t)nbk->cap);
        nbk->n = cnt;
        if (k < nins) { for (int j = 0; j < cnt; j++) nbk->v[j] = v; nbk->sum = cnt * cui__sq_val(q, v); }
        else { memcpy(nbk->v, b->v + off, sizeof(int) * (size_t)tail); nbk->sum = tsum; }
    }
    b->n = off; b->sum -= tsum;
    if (b->n == 0) {   /* cut at its start: it goes */
        cui__free(ui, b->v);
        memmove(q->b + bi, q->b + bi + 1, sizeof *q->b * (size_t)(q->nb - bi - 1));
        q->nb--;
        memset(&q->b[q->nb], 0, sizeof q->b[q->nb]);
    }
    q->n += ins;
}

/* ---- reading the text ----
 * In buffer mode the text is the caller's buffer; with a document it lies in pieces. What reads
 * the text goes through these: a byte, a line's bytes (no copy when they lie in one piece, which
 * is nearly always), and a walk over many lines that copies only a line that crosses pieces. */

/* the piece holding byte i, biased: q[i] is byte i for i in [*cs, *ce) */
static const char *cui__ed_chunk(const cui__ed *E, int i, int *cs, int *ce) {
    if (!E->doc) { *cs = 0; *ce = E->len; return E->buf; }
    cui__ed_ck *k = E->ck;
    if (!(k->q && i >= k->cs && i < k->ce)) {
        const char *p = cui__doc_chunk(E->doc, i, &k->cs, &k->ce);
        k->q = p ? p - k->cs : NULL;
    }
    *cs = k->cs; *ce = k->ce;
    return k->q;
}

/* the byte at i (0 at or past the end) */
static char cui__ed_ch(const cui__ed *E, int i) {
    if (!E->doc) return E->buf[i];
    if (i < 0 || i >= E->len) return 0;
    const cui__ed_ck *k = E->ck;
    if (k->q && i >= k->cs && i < k->ce) return k->q[i];
    int cs, ce;
    return cui__ed_chunk(E, i, &cs, &ce)[i];
}

/* Bytes [a, b): q with q[a, b) them. In one piece: no copy; across pieces: a copy in frame memory. */
static const char *cui__ed_span(const cui__ed *E, int a, int b) {
    if (!E->doc) return E->buf;
    static const char none[1];
    if (b <= a) return none - a;
    int cs, ce;
    const char *q = cui__ed_chunk(E, a, &cs, &ce);
    if (q && b <= ce) return q;
    char *c = cui__frame_alloc(E->ui, (size_t)(b - a) + 1);
    cui_text_doc_read(E->doc, a, b - a, c);
    return c - a;
}

static void cui__ed_read(const cui__ed *E, int a, int b, char *out) {
    if (b <= a) return;
    if (!E->doc) memcpy(out, E->buf + a, (size_t)(b - a));
    else cui_text_doc_read(E->doc, a, b - a, out);
}

static int cui__ed_ls(const cui__ed *E, int line) { return E->doc ? cui__doc_line_start(E->doc, line) : E->ls[line]; }
static int cui__ed_end(const cui__ed *E, int line) { return cui__ed_ls(E, line + 1) - 1; }

static int cui__ed_line_of(const cui__ed *E, int pos) {
    if (E->doc) return cui__doc_line_of(E->doc, CUI_CLAMP(pos, 0, E->len));
    int lo = 0, hi = E->nl - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (E->ls[mid] <= pos) lo = mid; else hi = mid - 1;
    }
    return lo;
}

/* line `line`: its bytes [*ls, *le) as q[*ls, *le) */
static const char *cui__ed_line(const cui__ed *E, int line, int *ls, int *le) {
    *ls = cui__ed_ls(E, line);
    *le = cui__ed_end(E, line);
    return cui__ed_span(E, *ls, *le);
}

/* Walks lines from a line start on, each line's bytes where they lie (a line across pieces is
 * copied to scratch the walk owns: cui__ed_lw_done). O(1) a line, no index lookups. */
typedef struct { const cui__ed *E; int pos; char *scr; int scap; } cui__ed_lw;

static cui__ed_lw cui__ed_lw_at(const cui__ed *E, int pos) { cui__ed_lw w = { E, pos, NULL, 0 }; return w; }
static void cui__ed_lw_done(cui__ed_lw *w) { cui__free(w->E->ui, w->scr); w->scr = NULL; w->scap = 0; }

/* the next line: [*ls, *le) (le: its line break or the end) as q[*ls, *le); NULL past the end */
static const char *cui__ed_lw_next(cui__ed_lw *w, int *ls, int *le) {
    const cui__ed *E = w->E;
    int a = w->pos;
    if (a > E->len) return NULL;
    *ls = a;
    if (!E->doc) {
        const char *p = cui__ed_find_byte(E->buf + a, (size_t)(E->len - a), '\n');
        *le = p ? (int)(p - E->buf) : E->len;
        w->pos = *le + 1;
        return E->buf;
    }
    int cs, ce;
    const char *q = a < E->len ? cui__ed_chunk(E, a, &cs, &ce) : NULL;
    if (q) {
        const char *p = cui__ed_find_byte(q + a, (size_t)(ce - a), '\n');
        if (p) { *le = (int)(p - q); w->pos = *le + 1; return q; }
        if (ce == E->len) { *le = E->len; w->pos = E->len + 1; return q; }
    }
    int e = a >= E->len ? E->len : cui__ed_end(E, cui__doc_line_of(E->doc, a));
    if (e - a + 1 > w->scap) { w->scap = e - a + 1024; w->scr = cui__realloc(E->ui, w->scr, (size_t)w->scap); }
    cui_text_doc_read(E->doc, a, e - a, w->scr);
    *le = e;
    w->pos = e + 1;
    return w->scr - a;
}

/* ---- text model ---- */

/* ---- byte scans ----
 * The libc scans run at about 4 GB/s here; a 50 MB text is read a few times when it is
 * replaced as a whole (a carriage return, the line breaks twice), so these go at memory
 * speed with SSE2 where it is baseline, and fall back to memchr elsewhere. */

#if defined(CUI__ED_SSE2)
static int cui__ed_ctz(unsigned m) {
#if defined(_MSC_VER)
    unsigned long i;
    _BitScanForward(&i, m);
    return (int)i;
#else
    return __builtin_ctz(m);
#endif
}
static int cui__ed_ctz64(uint64_t m) {
#if defined(_MSC_VER)
    unsigned long i;
    _BitScanForward64(&i, m);
    return (int)i;
#else
    return __builtin_ctzll(m);
#endif
}
#endif

/* d = buf + a gets t[0, n) and the line breaks of it go to out, as cui__ed_fill_nl does: the
 * text is read once, not twice (the second time from memory, for a big one) */
static int cui__ed_copy_fill(char *buf, int a, const char *t, int n, int *out) {
    int k = 0, i = 0;
#if defined(CUI__ED_SSE2)
    const __m128i v = _mm_set1_epi8('\n');
    for (; i + 64 <= n; i += 64) {
        uint64_t m = 0;
        for (int q = 0; q < 4; q++) {
            __m128i x = _mm_loadu_si128((const __m128i *)(t + i + q * 16));
            _mm_storeu_si128((__m128i *)(buf + a + i + q * 16), x);
            m |= (uint64_t)(unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, v)) << (q * 16);
        }
        while (m) { out[k++] = a + i + cui__ed_ctz64(m) + 1; m &= m - 1; }
    }
#endif
    memcpy(buf + a + i, t + i, (size_t)(n - i));
    return k + cui__ed_fill_nl(buf, a + i, a + n, out + k);
}

/* the length of a zero-terminated string, in aligned blocks (they never cross a page, so
 * reading the rest of the one the terminator is in is safe) */
static size_t cui__ed_strlen(const char *s) {
#if defined(CUI__ED_SSE2)
    const char *p = s;
    while (((uintptr_t)p & 15) != 0) { if (!*p) return (size_t)(p - s); p++; }
    const __m128i zero = _mm_setzero_si128();
    for (;; p += 16) {
        unsigned m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_load_si128((const __m128i *)p), zero));
        if (m) return (size_t)(p - s) + (size_t)cui__ed_ctz(m);
    }
#else
    return strlen(s);
#endif
}

static const char *cui__ed_rec_ins(const cui__ed_rec *q) { return q->ins ? q->ins : q->data + q->del_n; }
static void cui__ed_rec_free(cui_ctx *ui, cui__ed_rec *q) { cui__free(ui, q->data); free(q->ins); }   /* ins is a cui_code_editor_edit text: malloc'd, as a document takes it */

/* d[0, n) = s[0, n), and in the same pass: whether s holds a carriage return, and how many
 * line breaks (cui_code_editor_edit reads the text once anyway, to keep it). */
static size_t cui__ed_copy_scan(char *d, const char *s, size_t n, bool *has_cr) {
    size_t total = 0;
    *has_cr = false;
#if defined(CUI__ED_SSE2)
    const __m128i vn = _mm_set1_epi8('\n'), vr = _mm_set1_epi8('\r'), zero = _mm_setzero_si128();
    __m128i crs = zero;
    while (n >= 16) {
        size_t blocks = CUI_MIN(n / 16, (size_t)255);
        __m128i acc = zero;
        for (size_t j = 0; j < blocks; j++) {
            __m128i x = _mm_loadu_si128((const __m128i *)s + j);
            _mm_storeu_si128((__m128i *)d + j, x);
            acc = _mm_sub_epi8(acc, _mm_cmpeq_epi8(x, vn));
            crs = _mm_or_si128(crs, _mm_cmpeq_epi8(x, vr));
        }
        __m128i sum = _mm_sad_epu8(acc, zero);
        total += (size_t)_mm_cvtsi128_si32(sum) + (size_t)_mm_cvtsi128_si32(_mm_srli_si128(sum, 8));
        s += blocks * 16; d += blocks * 16; n -= blocks * 16;
    }
    if (_mm_movemask_epi8(crs)) *has_cr = true;
    for (; n > 0; n--, s++, d++) { *d = *s; total += *s == '\n'; if (*s == '\r') *has_cr = true; }
#else
    memcpy(d, s, n);
    *has_cr = cui__ed_find_byte(s, n, '\r') != NULL;
    total = cui__ed_count_byte(s, n, '\n');
#endif
    return total;
}

/* d[0, n) = s[0, n), and in the same pass the offsets of its line breaks (*lb, malloc'd: a document
 * takes them with the text) and whether it holds a carriage return; the number of line breaks. In
 * blocks, each indexed while it is still in the cache. */
static int cui__ed_copy_lb(char *d, const char *s, int n, bool *has_cr, int **lb) {
    int k = 0, cap = 0, *o = NULL;
    *has_cr = false;
    for (int a = 0; a < n; a += 65536) {
        int e = CUI_MIN(n, a + 65536);
        if (k + (e - a) > cap) {   /* at most a line break a byte */
            int nc = CUI_MAX(cap * 2, k + (e - a));
            int *no = realloc(o, sizeof(int) * (size_t)nc);
            if (!no) { free(o); *lb = NULL; return (int)cui__ed_copy_scan(d + a, s + a, (size_t)(n - a), has_cr) + k; }   /* (without the offsets) */
            o = no; cap = nc;
        }
        int got = cui__ed_copy_fill(d, a, s + a, e - a, o + k);
        for (int i = k; i < k + got; i++) o[i]--;   /* the line break, not the byte after it */
        k += got;
        if (!*has_cr && cui__ed_find_byte(d + a, (size_t)(e - a), '\r')) *has_cr = true;
    }
    if (cap > k + k / 4 + 1024) { int *no = realloc(o, sizeof(int) * (size_t)CUI_MAX(k, 1)); if (no) o = no; }
    *lb = o;
    return k;
}

/* A hash of the whole text (four lanes, so it runs at memory speed): without the app's
 * revision, the editor finds out this way whether the text changed since the last frame. */
static uint64_t cui__ed_hash_text(const char *p, size_t n) {
    uint64_t h[4] = { 0x9E3779B97F4A7C15ull ^ (uint64_t)n, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull };
    while (n >= 32) {
        for (int k = 0; k < 4; k++) {
            uint64_t w;
            memcpy(&w, p + k * 8, 8);
            h[k] = (h[k] ^ w) * 0xFF51AFD7ED558CCDull;
            h[k] ^= h[k] >> 29;
        }
        p += 32; n -= 32;
    }
    uint64_t r = h[0] ^ (h[1] * 31) ^ (h[2] * 961) ^ (h[3] * 29791);
    while (n-- > 0) r = (r ^ (unsigned char)*p++) * 0x100000001B3ull;
    return r ^ (r >> 31);
}

static void cui__ed_maxlen(cui__ed_ix *ix) {
    int m = 0;
    for (int i = 0; i < ix->nl; i++) if (ix->ls[i + 1] - 1 - ix->ls[i] > m) m = ix->ls[i + 1] - 1 - ix->ls[i];
    ix->maxlen = m;
}

/* The line index made from the whole text: the text changed outside the editor. Everything
 * kept for the old text goes: the wrap counts, the line states and the undo history (whose
 * offsets are for the old text). */
static void cui__ed_rebuild(cui_ctx *ui, cui__ed_state *st, const char *buf, int len) {
    cui__ed_ix *ix = &st->ix;
    int n = 1;   /* one pass: the index grows by the segment as it is read */
    CUI__GROW(ui, ix->ls, 0, ix->cap, 2);
    ix->ls[0] = 0;
    for (int a = 0; a < len; a += 16384) {
        int b = CUI_MIN(len, a + 16384);
        CUI__GROW(ui, ix->ls, n, ix->cap, (b - a) + 2);   /* at most a line break a byte */
        n += cui__ed_fill_nl(buf, a, b, ix->ls + n);
    }
    CUI__GROW(ui, ix->ls, n, ix->cap, 1);
    ix->ls[n] = len + 1;
    if (ix->cap - n > n / 4 + 4096) { ix->ls = cui__realloc(ui, ix->ls, sizeof(int) * (size_t)(n + 1)); ix->cap = n + 1; }
    ix->nl = n; ix->len = len; ix->ok = true;
    cui__ed_maxlen(ix);
    if (st->wc) st->wc->ok = false;
    if (st->mc) st->mc->ok = false;
    st->fc.on = false;
    cui__ed_lc_clear(st);
    if (st->mcur) cui__edm_spliced(st, 0, 0, 0, true);   /* another text: one cursor */
    cui__fold_clear(st->fold); cui__mini_reset(st->mm);   /* a new text: no folds, every minimap bar made again */
    cui__ed_hist *h = &st->hist;
    for (int i = 0; i < h->n; i++) cui__ed_rec_free(ui, &h->r[i]);
    h->n = h->pos = 0; h->bytes = 0;
    st->gen++;
}

/* Bring the index up to date with the caller's buffer at the start of a frame, and return
 * the text's length. With a revision (nonzero) the app promises the text changed only
 * through the editor while the revision stays the same, so nothing is read; without one
 * the text is hashed and compared. */
static int cui__ed_text_sync(cui_ctx *ui, cui__ed_state *st, char *buf, size_t cap, int rev) {
    cui__ed_ix *ix = &st->ix;
    if (rev && ix->ok && ix->rev == rev && (size_t)ix->len < cap && buf[ix->len] == 0) return ix->len;
    const char *z = cui__ed_find_byte(buf, cap, 0);
    if (!z) { buf[cap - 1] = 0; z = buf + cap - 1; }   /* never read past the capacity */
    int len = (int)(z - buf);
    uint64_t h = rev ? 0 : cui__ed_hash_text(buf, (size_t)len);
    if (!(ix->ok && ix->len == len && !rev && ix->rev == 0 && ix->hash == h)) cui__ed_rebuild(ui, st, buf, len);
    ix->hash = h; ix->rev = rev;
    return len;
}

/* Bytes [a, b) of the text became n bytes at a: the line index, the wrap counts and the
 * line states follow, each patched where the edit was. */
static void cui__ed_reindex(cui__ed *E, int a, int b, int n, const char *t) {
    cui__ed_ix *ix = &E->st->ix;
    int la = 0, lb = 0;
    {   /* the lines a and b were on, before the edit */
        int lo = 0, hi = ix->nl - 1;
        while (lo < hi) { int mid = (lo + hi + 1) / 2; if (ix->ls[mid] <= a) lo = mid; else hi = mid - 1; }
        la = lo; hi = ix->nl - 1;
        while (lo < hi) { int mid = (lo + hi + 1) / 2; if (ix->ls[mid] <= b) lo = mid; else hi = mid - 1; }
        lb = lo;
    }
    bool longest = false;   /* the edit touched a longest line: it may be shorter now */
    for (int i = la; i <= lb && !longest; i++) longest = ix->ls[i + 1] - 1 - ix->ls[i] >= ix->maxlen;
    bool fused = E->hint_nl != 0;   /* the line breaks are known: the new bytes are copied in as they are indexed */
    int k = fused ? E->hint_nl - 1 : (int)cui__ed_count_byte(E->buf + a, (size_t)n, '\n');
    E->hint_nl = 0;
    int d = k - (lb - la), delta = n - (b - a);
    CUI__GROW(E->ui, ix->ls, 0, ix->cap, ix->nl + d + 1);
    memmove(ix->ls + la + 1 + k, ix->ls + lb + 1, sizeof(int) * (size_t)(ix->nl - lb));
    ix->nl += d;
    for (int i = la + 1 + k; i <= ix->nl; i++) ix->ls[i] += delta;
    if (fused) cui__ed_copy_fill(E->buf, a, t, n, ix->ls + la + 1);
    else cui__ed_fill_nl(E->buf, a, a + n, ix->ls + la + 1);
    ix->len = E->len;
    if (longest) cui__ed_maxlen(ix);
    else for (int i = la; i <= la + k; i++) ix->maxlen = CUI_MAX(ix->maxlen, ix->ls[i + 1] - 1 - ix->ls[i]);
    E->ls = ix->ls; E->nl = ix->nl; E->maxlen = ix->maxlen;
    cui__ed_x_splice(E, la, lb, k);   /* the folds and the minimap first: the wrap counts below leave folded lines out */
    if (E->wrap && E->st->wc && E->st->wc->ok) {
        if (k > CUI__ED_BIG_LINES || lb - la > CUI__ED_BIG_LINES) { E->st->wc->ok = false; cui__ed_wrap_sync(E); }   /* guesses for all, as when opening */
        else cui__ed_wrap_splice(E, la, lb, k);
    }
    cui__ed_fold_rows(E, false);
    if (E->st->mc && E->st->mc->ok) cui__ed_mc_splice(E->ui, E->st->mc, la, lb, k);
    cui__ed_fc_splice(&E->st->fc, a, b, a + n);
    cui__ed_lc_splice(E->st, a, b, a + n);
    E->st->gen++;
}

/* Column after s[a, b) when it starts at column c: tabs go to the next stop,
 * every code point is one column. */
static int cui__ed_adv(const char *s, int a, int b, int tab, int c) {
    for (int i = a; i < b; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\t') c = (c / tab + 1) * tab;
        else if ((ch & 0xC0) != 0x80) c++;
    }
    return c;
}
/* Column of byte b in the line that starts at a. */
static int cui__ed_col(const char *s, int a, int b, int tab) { return cui__ed_adv(s, a, b, tab, 0); }

/* The byte boundary in [a, e) nearest to column x, when a is at column c. */
static int cui__ed_at_col0(const char *s, int a, int e, double x, int tab, int c) {
    int i = a;
    while (i < e) {
        int nc = s[i] == '\t' ? (c / tab + 1) * tab : c + 1;
        if (x < (double)(c + nc) * 0.5) break;
        c = nc;
        i = cui__utf8_next(s, e, i);
    }
    return i;
}
static int cui__ed_at_col(const char *s, int a, int e, double x, int tab) { return cui__ed_at_col0(s, a, e, x, tab, 0); }

/* ---- very long lines ----
 * A line longer than cui__ed_long_bytes (a minified file of tens of megabytes on one line) is never read whole in a
 * frame. Its columns come from a column index (cui__ed_lci): the column at every CUI__ED_LC_STEP bytes, found only as
 * far along the line as something needs (16 bytes at a time: tabs and UTF-8 continuation bytes counted with SSE2) and
 * kept for a few lines; an edit keeps the part before it. The view copies and colours only the bytes around the
 * columns in view (CUI__ED_LC_MARGIN on either side). Their colours restart at a safe point a little before them
 * (after a space or punctuation), so a string or comment opened further left may show in the wrong colour there; the
 * text, caret, selection, marks, brackets and find (its count, its steps and its highlights) are exact. Wrapped, such a
 * line is cut every row's width of columns exactly, not at word ends, and its rows are not indented. */
int cui__ed_long_bytes = 16384;
#define CUI__ED_LC_STEP 4096
#define CUI__ED_LC_MARGIN 512

static bool cui__ed_long(int ls, int le) { return le - ls > cui__ed_long_bytes; }

/* as cui__ed_adv over p[0, n): in runs of up to 4080 bytes, each counted at memory speed (its UTF-8 continuation bytes
 * summed in byte lanes) unless it holds a tab */
static int cui__ed_adv_fast(const char *p, int n, int tab, int c) {
    int i = 0;
#if defined(CUI__ED_SSE2)
    const __m128i vt = _mm_set1_epi8('\t'), vm = _mm_set1_epi8((char)0xC0), vc = _mm_set1_epi8((char)0x80), zero = _mm_setzero_si128();
    while (i + 16 <= n) {
        int blocks = CUI_MIN((n - i) / 16, 255);   /* a byte lane holds up to 255 */
        __m128i acc = zero, tabs = zero;
        for (int j = 0; j < blocks; j++) {
            __m128i x = _mm_loadu_si128((const __m128i *)(p + i) + j);
            tabs = _mm_or_si128(tabs, _mm_cmpeq_epi8(x, vt));
            acc = _mm_sub_epi8(acc, _mm_cmpeq_epi8(_mm_and_si128(x, vm), vc));
        }
        if (_mm_movemask_epi8(tabs)) c = cui__ed_adv(p, i, i + blocks * 16, tab, c);
        else {
            __m128i sum = _mm_sad_epu8(acc, zero);
            c += blocks * 16 - (_mm_cvtsi128_si32(sum) + _mm_cvtsi128_si32(_mm_srli_si128(sum, 8)));
        }
        i += blocks * 16;
    }
#endif
    return cui__ed_adv(p, i, n, tab, c);
}

/* the column after the text's bytes [a, b) when a is at column c, read where they lie */
static int cui__ed_adv_text(const cui__ed *E, int a, int b, int c) {
    while (a < b) {
        int cs, ce;
        const char *q = cui__ed_chunk(E, a, &cs, &ce);
        if (!q) break;
        int e = CUI_MIN(b, ce);
        c = cui__ed_adv_fast(q + a, e - a, E->tab, c);
        a = e;
    }
    return c;
}

/* the column index of the line [ls, le), made (empty) when it is not kept */
static cui__ed_lci *cui__ed_lc_get(const cui__ed *E, int ls, int le) {
    cui__ed_state *st = E->st;
    cui__ed_lci *best = &st->lc[0];
    for (int i = 0; i < CUI__ED_LC_N; i++) {
        cui__ed_lci *x = &st->lc[i];
        if (x->n > 0 && x->ls == ls && x->le == le) { x->used = ++st->lc_tick; return x; }
        if (x->used < best->used) best = x;
    }
    if (best->cap < 64) { free(best->cc); best->cc = malloc(sizeof(int) * 64); best->cap = best->cc ? 64 : 0; }
    best->ls = ls; best->le = le; best->used = ++st->lc_tick;
    best->n = best->cc ? 1 : 0;
    if (best->cc) best->cc[0] = 0;
    return best;
}

/* the index known up to checkpoint i (or the line's end) */
static void cui__ed_lc_fill(const cui__ed *E, cui__ed_lci *x, int i) {
    i = CUI_MIN(i, (x->le - x->ls) / CUI__ED_LC_STEP);
    if (i < x->n || x->n == 0) return;
    if (i + 1 > x->cap) {
        int c = CUI_MAX(i + 1, x->cap * 2);
        int *nc = realloc(x->cc, sizeof(int) * (size_t)c);
        if (!nc) return;
        x->cc = nc; x->cap = c;
    }
    for (int k = x->n; k <= i; k++) {
        int a = x->ls + (k - 1) * CUI__ED_LC_STEP;
        x->cc[k] = cui__ed_adv_text(E, a, a + CUI__ED_LC_STEP, x->cc[k - 1]);
    }
    x->n = i + 1;
}

/* the column of pos in the long line [ls, le) */
static int cui__ed_lc_col(const cui__ed *E, int ls, int le, int pos) {
    cui__ed_lci *x = cui__ed_lc_get(E, ls, le);
    pos = CUI_CLAMP(pos, ls, le);
    if (!x->n) return cui__ed_adv_text(E, ls, pos, 0);
    int k = (pos - ls) / CUI__ED_LC_STEP;
    cui__ed_lc_fill(E, x, k);
    k = CUI_MIN(k, x->n - 1);
    return cui__ed_adv_text(E, ls + k * CUI__ED_LC_STEP, pos, x->cc[k]);
}

/* The byte of the long line [ls, le) at column x: the nearest boundary (as cui__ed_at_col), or with `ge` the first
 * code point that starts at or after it. */
static int cui__ed_lc_find(const cui__ed *E, int ls, int le, double col, bool ge) {
    cui__ed_lci *x = cui__ed_lc_get(E, ls, le);
    int k = 0, c = 0, last = (le - ls) / CUI__ED_LC_STEP;
    if (x->n) {
        while (x->n - 1 < last && x->cc[x->n - 1] <= col) { int had = x->n; cui__ed_lc_fill(E, x, x->n - 1 + 256); if (x->n == had) break; }
        int lo = 0, hi = x->n - 1;   /* the last checkpoint at or before col */
        while (lo < hi) { int m = (lo + hi + 1) / 2; if (x->cc[m] <= col) lo = m; else hi = m - 1; }
        k = lo; c = x->cc[k];
    }
    int a = ls + k * CUI__ED_LC_STEP;
    while (a < le && ((unsigned char)cui__ed_ch(E, a) & 0xC0) == 0x80) a++;   /* to a code point: the same column */
    int e = CUI_MIN(le, a + CUI__ED_LC_STEP + 8);
    if (!x->n) e = le;
    const char *sp = cui__ed_span(E, a, e);
    if (!ge) return cui__ed_at_col0(sp, a, e, col, E->tab, c);
    int i = a;
    while (i < e && c < col) { c = sp[i] == '\t' ? (c / E->tab + 1) * E->tab : c + 1; i = cui__utf8_next(sp, e, i); }
    return i;
}

/* An edit turned bytes [a, b0) into [a, b1): the indexes of lines before it move, the one it was in keeps what lies
 * before it, the ones it reached go. */
static void cui__ed_lc_splice(cui__ed_state *st, int a, int b0, int b1) {
    for (int i = 0; i < CUI__ED_LC_N; i++) {
        cui__ed_lci *x = &st->lc[i];
        if (!x->n) continue;
        int d = b1 - b0;
        if (b0 <= x->ls - 1) { x->ls += d; x->le += d; }
        else if (a > x->le) continue;
        else if (a >= x->ls && b0 <= x->le) { x->le += d; x->n = CUI_MIN(x->n, (a - x->ls) / CUI__ED_LC_STEP + 1); }
        else x->n = 0;
    }
}
static void cui__ed_lc_clear(cui__ed_state *st) { for (int i = 0; i < CUI__ED_LC_N; i++) st->lc[i].n = 0; }

/* Where the colours of a stretch of a long line restart, at or a little before x (after la): just after a comma or
 * semicolon that follows the end of a value (`},` `"`, `1,`: outside a string in JSON and most code), else just after
 * a space or punctuation, else x itself. */
static int cui__ed_safe_start(const cui__ed *E, int la, int x) {
    for (int i = x, lim = CUI_MAX(la + 1, x - 1024); i > lim; i--) {
        char c = cui__ed_ch(E, i - 1), v = cui__ed_ch(E, i - 2);
        if ((c == ',' || c == ';') && (v == '}' || v == ']' || v == ')' || v == '"' || v == '\'' || cui__edit_is_word((unsigned char)v))) return i;
    }
    for (int i = x, lim = CUI_MAX(la, x - 256); i > lim; i--) {
        char c = cui__ed_ch(E, i - 1);
        if (c == ' ' || c == ',' || c == ';' || c == '{' || c == '}' || c == '[' || c == ']' || c == '(' || c == ')' || c == '>') return i;
    }
    return x;
}

/* the column of pos in line `line` */
static int cui__ed_col_at(const cui__ed *E, int line, int pos) {
    int ls = cui__ed_ls(E, line), le = cui__ed_end(E, line);
    if (cui__ed_long(ls, le)) return cui__ed_lc_col(E, ls, le, pos);
    return cui__ed_col(cui__ed_span(E, ls, pos), ls, pos, E->tab);
}

static int cui__ed_pos(const cui__ed *E, int line, double col) {
    line = CUI_CLAMP(line, 0, E->nl - 1);
    int ls = cui__ed_ls(E, line), le = cui__ed_end(E, line);
    if (cui__ed_long(ls, le)) return cui__ed_lc_find(E, ls, le, col, false);
    const char *s = cui__ed_span(E, ls, le);
    return cui__ed_at_col(s, ls, le, col, E->tab);
}

static int cui__ed_caret_col(const cui__ed *E, int pos) { return cui__ed_col_at(E, cui__ed_line_of(E, pos), pos); }

/* first character of the line that is not a space or a tab */
static int cui__ed_first_text(const cui__ed *E, int line) {
    int i = cui__ed_ls(E, line), e = cui__ed_end(E, line);
    while (i < e && (cui__ed_ch(E, i) == ' ' || cui__ed_ch(E, i) == '\t')) i++;
    return i;
}

/* ---- soft wrapping ----
 * With `.wrap` a line is cut into rows of at most `wcols` columns. A row
 * breaks after a space or punctuation where it can, inside a word where it
 * must; continuation rows start at the column of the line's indentation
 * (but leave at least CUI__ED_KEEP columns for text). Tab stops count from
 * the row's own first column. Row starts are never stored: the walk below
 * finds them from the line's bytes, and only the number of rows per line is
 * cached (cui__ed_wc), so a long line costs one walk when it changes and
 * one more for each frame in which it is in view. */

#define CUI__ED_KEEP 20

static bool cui__ed_ws(char c) { return c == ' ' || c == '\t'; }
static bool cui__ed_brk_after(char c) {
    switch (c) {
    case ' ': case '\t': case ',': case ';': case ')': case ']': case '}': case '-': case '/': case '|': case '&': return true;
    default: return false;
    }
}

/* Columns a continuation row of the line s[ls, le) is indented by. */
static int cui__ed_wrap_ind(const cui__ed *E, const char *s, int ls, int le) {
    int i = ls;
    while (i < le && cui__ed_ws(s[i])) i++;
    return CUI_MIN(cui__ed_adv(s, ls, i, E->tab, 0), CUI_MAX(0, E->wcols - CUI__ED_KEEP));
}

/* The rows of the line s[ls, le): writes the start of each into rs (up to cap)
 * and returns how many there are. */
static int cui__ed_wrap_walk(const cui__ed *E, const char *s, int ls, int le, int *rs, int cap) {
    int W = E->wcols, tab = E->tab, ind = cui__ed_wrap_ind(E, s, ls, le), a = ls, n = 0;
    for (;;) {
        if (rs && n < cap) rs[n] = a;
        n++;
        int i = a, col = n == 1 ? 0 : ind, brk = -1, end = le;
        bool text = false;
        while (i < le) {
            char c = s[i];
            int nx = i + 1, nc = c == '\t' ? (col / tab + 1) * tab : col + 1;
            while (nx < le && ((unsigned char)s[nx] & 0xC0) == 0x80) nx++;   /* the next code point */
            if (nc > W) {
                if (cui__ed_ws(c)) { while (i < le && cui__ed_ws(s[i])) i++; end = i; }   /* spaces hang past the edge */
                else end = brk > a ? brk : i > a ? i : nx;
                break;
            }
            if (!cui__ed_ws(c)) text = true;
            col = nc;
            i = nx;
            if (text && cui__ed_brk_after(c)) brk = i;
        }
        if (end >= le) break;
        a = end;
    }
    return n;
}

static int cui__ed_line_rows(const cui__ed *E, int line) {
    if (cui__fold_hidden(E->st->fold, line)) return 0;   /* folded away */
    int ls = cui__ed_ls(E, line), le = cui__ed_end(E, line);
    if (cui__ed_long(ls, le)) {   /* cut every wcols columns: the column index says how many */
        int cols = cui__ed_lc_col(E, ls, le, le);
        return CUI_MAX(1, (cols + E->wcols - 1) / E->wcols);
    }
    const char *s = cui__ed_span(E, ls, le);
    if (le - ls <= E->wcols && !memchr(s + ls, '\t', (size_t)(le - ls))) return 1;
    return cui__ed_wrap_walk(E, s, ls, le, NULL, 0);
}

static void cui__ed_wc_free(cui_ctx *ui, cui__ed_state *st) {
    if (!st->wc) return;
    cui__sq_free(ui, &st->wc->rows); cui__free(ui, st->wc);
    st->wc = NULL;
}
static void cui__ed_mc_free(cui_ctx *ui, cui__ed_state *st) {
    cui__ed_job_drop(&st->sjob);
    if (!st->mc) return;
    cui__sq_free(ui, &st->mc->st); cui__free(ui, st->mc);
    st->mc = NULL;
}
static CUI__COLD void cui__ed_dtor(cui_ctx *ui, void *data) {
    cui__ed_state *st = data;
    cui__ed_wc_free(ui, st); cui__ed_mc_free(ui, st);
    cui__edm_free(ui, st);
    cui__fold_free(ui, st->fold); cui__mini_free(ui, st->mm);
    cui__ed_job_drop(&st->rjob);   /* a job still running only hears that it may stop: it frees itself */
    cui__ed_job_drop(&st->cjob);
    cui__ed_job_drop(&st->fjob);
    for (int i = 0; i < CUI__ED_LC_N; i++) free(st->lc[i].cc);
    for (int i = 0; i < st->hist.n; i++) cui__ed_rec_free(ui, &st->hist.r[i]);
    cui__free(ui, st->hist.r);
    cui__free(ui, st->ix.ls);
    free(st->pend_text);
    free(st->pend_lb);
    cui_text_prepared_free(st->pend_prep);
    cui__free(ui, st->fc.b);
    for (int i = 0; i < st->ed.undo_count; i++) cui__free(ui, st->ed.undo[i]);   /* the text fields' history, unused here */
}

/* a document's line lengths, a block (CUI__SQ_B lines) at a time, as guesses of their rows, with the block's sum */
typedef struct { cui__sq *q; int b, W; } cui__ed_wfill;
static void cui__ed_wfill_emit(void *u, const int *lens, int n) {
    cui__ed_wfill *f = u;
    if (f->b >= f->q->nb) return;
    cui__sqb *bk = &f->q->b[f->b++];
    int s = 0, W = f->W, cnt = CUI_MIN(n, bk->n);
    for (int k = 0; k < cnt; k++) {
        int r = lens[k] > W ? (lens[k] + W - 1) / W : 1;
        bk->v[k] = -r; s += r;
    }
    bk->sum = s;
}

/* Bring the counts up to date at the start of a frame: all lines are counted when there are
 * none yet, the text changed outside the editor, or the row width or tab size changed. */
static void cui__ed_wrap_sync(cui__ed *E) {
    cui_ctx *ui = E->ui;
    cui__ed_state *st = E->st;
    if (!st->wc) {
        st->wc = cui__alloc(ui, sizeof *st->wc);
        memset(st->wc, 0, sizeof *st->wc);
        st->wc->rows.sums = true;
    }
    cui__ed_wc *wc = st->wc;
    int nl = E->nl, key = E->wcols * 32 + E->tab;
    if (wc->ok && wc->n == nl && wc->key == key) return;
    cui__sq *q = &wc->rows;
    cui__sq_fill(ui, q, nl, E->doc ? INT_MIN : 1);   /* full blocks in order: line i is block i / B, slot i % B */
    if (!E->doc) {
        const char *tab_at = NULL, *tend = E->buf + E->len;   /* the next tab: one scan finds them all, line by line */
        for (int i = 0; i < nl; i++) {
            int ls = E->ls[i], n = E->ls[i + 1] - 1 - ls, r;
            if (n <= E->wcols) {   /* fits: one row, unless a tab may widen it (then its count is found when in view) */
                if (!tab_at || tab_at < E->buf + ls) { tab_at = cui__ed_find_byte(E->buf + ls, (size_t)(E->len - ls), '\t'); if (!tab_at) tab_at = tend; }
                r = tab_at >= E->buf + ls + n ? 1 : -1;
            } else r = -((n + E->wcols - 1) / E->wcols);
            q->b[i / CUI__SQ_B].v[i % CUI__SQ_B] = r;
        }
    } else {   /* from the document's line break index, reading no text: a line that fits is guessed at one row (a tab
                * may widen it) and counted when in view, as a longer one is */
        cui__ed_wfill wf = { q, 0, E->wcols };
        cui__doc_line_lengths(E->doc, cui__ed_wfill_emit, &wf);
        q->fixed = 0;
        wc->n = nl; wc->ok = true; wc->key = key;
        cui__ed_fold_rows(E, true);
        return;
    }
    for (int b = 0; b < q->nb; b++) {
        int s = 0;
        for (int k = 0; k < q->b[b].n; k++) s += abs(q->b[b].v[k]);
        q->b[b].sum = s;
    }
    q->fixed = 0;
    wc->n = nl; wc->ok = true; wc->key = key;
    cui__ed_fold_rows(E, true);   /* folded lines take no rows */
}

/* An edit replaced lines [la, lb] with lines [la, la + k]: those are counted, the rest move. */
static void cui__ed_wrap_splice(cui__ed *E, int la, int lb, int k) {
    cui__ed_wc *wc = E->st->wc;
    cui__sq_splice(E->ui, &wc->rows, la, lb - la + 1, k + 1, 1);
    wc->n += k - (lb - la);
    for (int i = la; i <= la + k; i++) cui__sq_set(E->ui, &wc->rows, i, cui__ed_line_rows(E, i));
}

/* Count lines [l0, l1) whose rows are still a guess; the rows below them move. Returns
 * whether any count differed from its guess. */
static bool cui__ed_wrap_count(const cui__ed *E, int l0, int l1) {
    cui__ed_wc *wc = E->st->wc;
    bool moved = false;
    for (int i = CUI_MAX(0, l0); i < CUI_MIN(l1, wc->n); i++) {
        int v = cui__sq_get(E->ui, &wc->rows, i);
        if (v > 0) continue;
        int r = cui__ed_line_rows(E, i);
        if (r != -v) moved = true;
        cui__sq_set(E->ui, &wc->rows, i, r);
    }
    return moved;
}

static int cui__ed_total_rows(const cui__ed *E) { return cui__sq_total(E->ui, &E->st->wc->rows); }
static int cui__ed_row_of_line(const cui__ed *E, int line) { return cui__sq_prefix(E->ui, &E->st->wc->rows, line); }

/* The line that row `row` (counted from the top of the text) belongs to. */
static int cui__ed_line_of_row(const cui__ed *E, int row) {
    return CUI_CLAMP(cui__sq_find(E->ui, &E->st->wc->rows, CUI_MAX(0, row)), 0, E->nl - 1);
}

/* A line cut into rows: rows [j0, j0 + nr) of its n are known, row j being bytes [rs[j - j0], rs[j - j0 + 1]), the last
 * one up to le; s holds those bytes. A line of usual length has all its rows (j0 0, nr n); a very long one only those
 * asked for, its row j starting at the first code point at column j * wcols or after (c0: that code point's column
 * past it, for a tab across the cut). */
typedef struct { int line, ls, le, n, ind, j0, nr; int *rs; const char *s; bool lng; int *rc; } cui__ed_lr;

/* the start of row j of the long line [ls, le) and the column it begins at within the row */
static int cui__ed_lrow_start(const cui__ed *E, int ls, int le, int j, int *c0) {
    if (j <= 0) { if (c0) *c0 = 0; return ls; }
    int a = cui__ed_lc_find(E, ls, le, (double)j * E->wcols, true);
    if (c0) *c0 = cui__ed_lc_col(E, ls, le, a) - j * E->wcols;
    return a;
}

/* line `line` cut into rows: all of them, or for a very long line rows [j0, j1) */
static void cui__ed_lr_range(const cui__ed *E, int line, int j0, int j1, cui__ed_lr *R) {
    cui__ed_wrap_count(E, line, line + 1);
    int n = CUI_MAX(1, cui__sq_get(E->ui, &E->st->wc->rows, line));
    R->line = line; R->rc = NULL;
    R->ls = cui__ed_ls(E, line); R->le = cui__ed_end(E, line);
    R->lng = cui__ed_long(R->ls, R->le);
    if (R->lng) {
        R->n = n; R->ind = 0;
        R->j0 = CUI_CLAMP(j0, 0, n - 1);
        R->nr = CUI_CLAMP(j1, R->j0 + 1, n) - R->j0;
        R->rs = cui__frame_alloc(E->ui, sizeof(int) * (size_t)(R->nr + 1));
        for (int i = 0; i <= R->nr; i++) R->rs[i] = R->j0 + i >= n ? R->le : cui__ed_lrow_start(E, R->ls, R->le, R->j0 + i, NULL);
        R->s = cui__ed_span(E, R->rs[0], R->rs[R->nr]);
        return;
    }
    R->s = cui__ed_span(E, R->ls, R->le);
    R->rs = cui__frame_alloc(E->ui, sizeof(int) * (size_t)(n + 1));
    R->ind = cui__ed_wrap_ind(E, R->s, R->ls, R->le);
    R->n = CUI_MIN(n, cui__ed_wrap_walk(E, R->s, R->ls, R->le, R->rs, n));
    R->rs[R->n] = R->le;
    R->j0 = 0; R->nr = R->n;
}
static void cui__ed_lr_get(const cui__ed *E, int line, cui__ed_lr *R) { cui__ed_lr_range(E, line, 0, INT_MAX, R); }

/* the column row j of R starts at (its own: the indentation of a continuation row, or past a cut tab) */
static int cui__ed_lr_c0(const cui__ed *E, const cui__ed_lr *R, int j) {
    if (!R->lng) return j ? R->ind : 0;
    int c0;
    cui__ed_lrow_start(E, R->ls, R->le, j, &c0);
    return c0;
}

/* The row of R holding pos; a caret on a row boundary belongs to the row below, unless `aff`. */
static int cui__ed_lr_row(const cui__ed_lr *R, int pos, bool aff) {
    int lo = 0, hi = R->nr - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (R->rs[mid] <= pos) lo = mid; else hi = mid - 1;
    }
    if (aff && lo > 0 && pos == R->rs[lo]) lo--;
    return R->j0 + lo;
}

/* line `line` cut into rows, with the row holding pos among those known: its index in *j */
static void cui__ed_lr_at(const cui__ed *E, int line, int pos, bool aff, cui__ed_lr *R, int *j) {
    int ls = cui__ed_ls(E, line), le = cui__ed_end(E, line), guess = 0;
    if (cui__ed_long(ls, le)) {   /* the row from the column: the one before and after, for a cut tab and an end */
        cui__ed_wrap_count(E, line, line + 1);
        guess = cui__ed_lc_col(E, ls, le, pos) / E->wcols;
        cui__ed_lr_range(E, line, guess - 1, guess + 2, R);
    } else cui__ed_lr_get(E, line, R);
    *j = cui__ed_lr_row(R, pos, aff);
}

/* Where pos is: its row counted from the top of the text, and its column in that row. */
static int cui__ed_vrow(const cui__ed *E, int pos, int *col) {
    cui__ed_lr R;
    int line = cui__ed_line_of(E, pos), j;
    cui__ed_lr_at(E, line, pos, E->st->aff_pos == pos, &R, &j);
    if (col) *col = cui__ed_adv(R.s, R.rs[j - R.j0], pos, E->tab, cui__ed_lr_c0(E, &R, j));
    return cui__ed_row_of_line(E, line) + j;
}

/* The byte nearest to column x of row `vrow`. *aff: it is the end of a row that goes on. */
static int cui__ed_vpick(const cui__ed *E, int vrow, double x, bool *aff) {
    cui__ed_lr R;
    vrow = CUI_CLAMP(vrow, 0, cui__ed_total_rows(E) - 1);
    int line = cui__ed_line_of_row(E, vrow), j = vrow - cui__ed_row_of_line(E, line);
    cui__ed_lr_range(E, line, j, j + 1, &R);
    j = CUI_CLAMP(j, R.j0, R.j0 + R.nr - 1);
    int e = R.rs[j - R.j0 + 1];
    int pos = cui__ed_at_col0(R.s, R.rs[j - R.j0], e, x, E->tab, cui__ed_lr_c0(E, &R, j));
    if (aff) *aff = j + 1 < R.n && pos == e;
    return pos;
}

/* Rows on screen, wrapped or not, from the top of the text, with folded lines (see "folding") left out: wrapped, they
 * take no rows in the wrap counts; unwrapped, a row is a line shown. The rows, a row's line (unwrapped: past the end
 * it goes on past the last line), a line's row, and the byte nearest column x of a row. */
static int cui__ed_rows(const cui__ed *E) { return E->wrap ? cui__ed_total_rows(E) : E->nl - (E->st->fold ? E->st->fold->hidden : 0); }
static int cui__ed_rline(const cui__ed *E, int row) { return E->wrap ? cui__ed_line_of_row(E, row) : cui__fold_line(E->st->fold, row); }
static int cui__ed_lrow(const cui__ed *E, int line) { return E->wrap ? cui__ed_row_of_line(E, line) : cui__fold_row(E->st->fold, line); }
static int cui__ed_rpick(const cui__ed *E, int row, double x, bool *aff) {
    if (E->wrap) return cui__ed_vpick(E, row, x, aff);
    if (aff) *aff = false;
    int line = cui__ed_rline(E, row);
    if (line >= E->nl) line = cui__fold_prev(E->st->fold, E->nl - 1);   /* below the end: the last line shown */
    return cui__ed_pos(E, line, x);
}

/* ---- documents ----
 * With `.doc` the text is a cui_text_doc that other editors, and the app, may change too. The
 * document logs every edit (its bytes, and its lines before and after). At the start of a frame,
 * and right after each of its own edits, an editor takes the edits it has not seen: its wrap
 * counts, line states and match counts are patched over the lines they touched (once, over the
 * range covering them all), its caret and selection move with the text, and an edit by someone
 * else above the view keeps the lines in view where they are. When the log no longer reaches
 * back that far, or the whole text was set, the caches start over as for a new text. */

/* Where a position goes when bytes [a, b0) became [a, b1): past the change it moves with the
 * text, inside the removed bytes it goes to the end of the new ones. */
static int cui__ed_map(int p, int a, int b0, int b1) { return p < a ? p : p >= b0 ? p + (b1 - b0) : b1; }

static void cui__ed_doc_sync(cui__ed *E, bool own) {
    cui__ed_state *st = E->st;
    cui_text_doc *d = E->doc;
    cui_edit_state *e = &st->ed;
    unsigned rev = cui_text_doc_revision(d), seen = st->doc_seen;
    E->len = cui_text_doc_length(d); E->nl = cui_text_doc_line_count(d); E->maxlen = cui__doc_maxlen(d);
    E->ck->q = NULL;   /* the pieces may have been cut */
    bool same = st->doc == d && st->doc_serial == cui__doc_serial(d);
    if (same && seen == rev) return;
    if (!same || rev - seen > CUI__DOC_LOG || (int)(seen - cui__doc_base_rev(d)) < 0) {   /* start over */
        if (st->wc) st->wc->ok = false;
        if (st->mc) st->mc->ok = false;
        st->fc.on = false;
        cui__ed_lc_clear(st);
        if (st->mcur) cui__edm_spliced(st, 0, 0, 0, true);
        cui__fold_clear(st->fold); cui__mini_reset(st->mm);
        st->doc = d; st->doc_serial = cui__doc_serial(d); st->doc_seen = rev; st->doc_mine = 0;
        st->gen++;
        e->cursor = CUI_CLAMP(e->cursor, 0, E->len); e->anchor = CUI_CLAMP(e->anchor, 0, E->len);
        return;
    }
    cui_ctx *ui = E->ui;
    cui__ed_wc *wc = st->wc && st->wc->ok ? st->wc : NULL;
    double lh = st->lh_seen, top_row = 0;
    int top = -1;
    if (!own && lh > 0) {   /* the line at the top of the view, to keep there */
        int row = (int)floor(st->sy / lh);
        top = wc ? cui__sq_find(ui, &wc->rows, row) : cui__fold_line(st->fold, row);
        top_row = wc ? cui__sq_prefix(ui, &wc->rows, top) : cui__fold_row(st->fold, top);
    }
    bool on = false, lon = false;
    int a = 0, b0 = 0, b1 = 0, la = 0, lb0 = 0, lb1 = 0, tlen = E->len;
    for (unsigned r = seen + 1; r != rev + 1; r++) tlen -= cui__doc_splice_at(d, r)->b1 - cui__doc_splice_at(d, r)->b0;   /* the length before them */
    for (unsigned r = seen + 1; r != rev + 1; r++) {
        const cui__tsplice *s = cui__doc_splice_at(d, r);
        bool whole = s->a == 0 && s->b0 == tlen;   /* the whole text replaced (a format, a reload): positions stay where they were */
        tlen += s->b1 - s->b0;
        cui__ed_span_add(&on, &a, &b0, &b1, s->a, s->b0 - s->a, s->b1 - s->a);
        cui__ed_span_add(&lon, &la, &lb0, &lb1, s->la, s->lb - s->la + 1, s->k + 1);   /* lines [la, lb] became [la, la + k] */
        if (own) cui__ed_span_add(&E->rep_on, &E->rep_a, &E->rep_b0, &E->rep_b1, s->a, s->b0 - s->a, s->b1 - s->a);
        else if (whole) {
            e->cursor = CUI_MIN(e->cursor, s->b1); e->anchor = CUI_MIN(e->anchor, s->b1); e->last_cursor = CUI_MIN(e->last_cursor, s->b1);
            st->drag_a = CUI_MIN(st->drag_a, s->b1); st->drag_b = CUI_MIN(st->drag_b, s->b1);
        } else {
            e->cursor = cui__ed_map(e->cursor, s->a, s->b0, s->b1);
            e->anchor = cui__ed_map(e->anchor, s->a, s->b0, s->b1);
            e->last_cursor = cui__ed_map(e->last_cursor, s->a, s->b0, s->b1);
            st->drag_a = cui__ed_map(st->drag_a, s->a, s->b0, s->b1);
            st->drag_b = cui__ed_map(st->drag_b, s->a, s->b0, s->b1);
        }
        if (top >= 0 && !whole) top = top < s->la ? top : top > s->lb ? top + s->k - (s->lb - s->la) : s->la;
        cui__ed_fc_splice(&st->fc, s->a, s->b0, s->b1);
        cui__ed_lc_splice(st, s->a, s->b0, s->b1);
        if (st->mcur) cui__edm_spliced(st, s->a, s->b0, s->b1, whole);
        if (st->fold) cui__fold_splice(ui, st->fold, s->la, s->lb, s->k);   /* the folds edit by edit (at most the log's): one span
                                                                              * over an undo step of edits at many cursors would take
                                                                              * in the folded lines between them, and open them */
    }
    /* old lines [la, lb0) are new lines [la, lb1) */
    int old_nl = E->nl - (lb1 - lb0), lb = lb0 - 1, k = lb1 - 1 - la;
    if (st->mm) cui__mini_splice(ui, st->mm, la, lb, k);   /* the minimap's bars over the span, once */
    if (wc) {
        if (wc->n != old_nl || k > CUI__ED_BIG_LINES || lb - la > CUI__ED_BIG_LINES || !E->wcols) wc->ok = false;   /* counted again, as when opening */
        else cui__ed_wrap_splice(E, la, lb, k);
    }
    cui__ed_fold_rows(E, false);
    if (st->mc && st->mc->ok) {
        if (st->mc->n != old_nl) st->mc->ok = false;
        else cui__ed_mc_splice(ui, st->mc, la, lb, k);
    }
    if (top >= 0) {
        double nrow = wc && wc->ok ? cui__sq_prefix(ui, &wc->rows, CUI_MIN(top, wc->n - 1)) : cui__fold_row(st->fold, top);
        st->sy = CUI_MAX(0.0, st->sy + (nrow - top_row) * lh);
    }
    if (!own) { e->last_edit = 0; st->aff_pos = -1; }   /* typing after someone else's edit is a new undo step */
    e->cursor = CUI_CLAMP(e->cursor, 0, E->len); e->anchor = CUI_CLAMP(e->anchor, 0, E->len);
    st->gen++;
    st->doc_seen = rev;
}

/* Bytes [a, b) become t[0, n): one move of the text after them. */
static void cui__ed_splice(cui__ed *E, int a, int b, const char *t, int n) {
    memmove(E->buf + a + n, E->buf + b, (size_t)(E->len - b + 1));
    if (!E->hint_nl) memcpy(E->buf + a, t, (size_t)n);   /* else reindex copies it */
    E->len += n - (b - a);
    cui__ed_reindex(E, a, b, n, t);
    cui__ed_span_add(&E->rep_on, &E->rep_a, &E->rep_b0, &E->rep_b1, a, b - a, n);
    if (E->st->mcur) cui__edm_spliced(E->st, a, b, a + n, false);
}

/* ---- undo ---- */

#define CUI__ED_UNDO_BYTES ((size_t)256 << 20)   /* past this the oldest steps go (one step always stays) */

static void cui__ed_hist_trim(cui_ctx *ui, cui__ed_hist *h) {
    while (h->n > 0 && (h->r[h->n - 1].group - h->r[0].group + 1 > CUI__UNDO_MAX ||
                        (h->bytes > CUI__ED_UNDO_BYTES && h->r[0].group != h->r[h->n - 1].group))) {
        int g = h->r[0].group, k = 0;
        while (k < h->n && h->r[k].group == g) { h->bytes -= (size_t)(h->r[k].del_n + h->r[k].ins_n); cui__ed_rec_free(ui, &h->r[k]); k++; }
        memmove(h->r, h->r + k, sizeof *h->r * (size_t)(h->n - k));
        h->n -= k; h->pos -= k;
    }
}

/* The record for an edit of [a, b) into m bytes, about to be made: it holds the removed bytes,
 * and room for the new ones (filled by the caller). kind: 1 typing, 2 deleting, 3 other; as in
 * the text fields, edits of the same kind at the caret within a second are one step, and
 * typing or deleting next to the last record grows that record. */
static char *cui__ed_record(cui__ed *E, int a, int b, int m, int kind, char *own) {
    cui_ctx *ui = E->ui;
    cui__ed_hist *h = &E->st->hist;
    cui_edit_state *e = &E->st->ed;
    bool merge = !own && ui->time - e->last_edit < 1.0 && h->pos > 0 && !h->r[h->pos - 1].ins && h->pos == h->n && kind == e->last_kind && kind != 3 && e->cursor == e->last_cursor;
    if (E->mjoin && !own && h->pos > 0 && h->pos == h->n && !h->r[h->pos - 1].ins) merge = true;   /* several cursors: one step */
    /* an open undo group: every edit after its first is part of that step */
    bool grp = E->st->ugroup && E->st->ugroup_on && h->pos > 0 && h->pos == h->n;
    if (grp && !own && !h->r[h->pos - 1].ins) merge = true;
    if (E->st->ugroup) E->st->ugroup_on = true;
    e->last_edit = ui->time;
    e->last_kind = kind;
    for (int i = h->pos; i < h->n; i++) { h->bytes -= (size_t)(h->r[i].del_n + h->r[i].ins_n); cui__ed_rec_free(ui, &h->r[i]); }
    h->n = h->pos;
    int del = b - a;
    h->bytes += (size_t)(del + m);
    if (merge) {
        cui__ed_rec *q = &h->r[h->n - 1];
        if (del == 0 && q->del_n == 0 && a == q->at + q->ins_n) {   /* typing on */
            q->data = cui__realloc(ui, q->data, (size_t)(q->ins_n + m) + 1);
            q->ins_n += m;
            return q->data + q->ins_n - m;
        }
        if (m == 0 && q->ins_n == 0 && (b == q->at || a == q->at)) {   /* Backspace or Delete on */
            char *d = cui__alloc(ui, (size_t)(q->del_n + del) + 1);
            if (b == q->at) { memcpy(d, E->buf + a, (size_t)del); memcpy(d + del, q->data, (size_t)q->del_n); q->at = a; }
            else { memcpy(d, q->data, (size_t)q->del_n); memcpy(d + q->del_n, E->buf + a, (size_t)del); }
            cui__free(ui, q->data);
            q->data = d;
            q->del_n += del;
            return d + q->del_n;
        }
    } else if (!grp) {
        h->group = (h->n ? h->r[h->n - 1].group : 0) + 1;
    }
    if (grp) h->group = h->r[h->n - 1].group;   /* a merge that found nothing to grow: a record of the same step */
    CUI__GROW(ui, h->r, h->n, h->cap, 1);
    cui__ed_rec *q = &h->r[h->n++];
    q->at = a; q->del_n = del; q->ins_n = m;
    q->caret = e->cursor;
    q->group = h->group;
    q->ins = own;
    q->data = cui__alloc(ui, (size_t)(own ? del : del + m) + 1);
    memcpy(q->data, E->buf + a, (size_t)del);
    h->pos = h->n;
    cui__ed_hist_trim(ui, h);
    return !own && h->n ? h->r[h->n - 1].data + del : NULL;
}

/* One step back, or forward with redo; false when there is none (or it no longer fits). The
 * caret lands where it was before the step, or after it when it is redone. */
static bool cui__ed_undo(cui__ed *E, bool redo) {
    cui__ed_hist *h = &E->st->hist;
    cui_edit_state *e = &E->st->ed;
    if (E->doc) {   /* the document's history, shared by its editors */
        int caret = 0;
        if (!cui__doc_undo(E->doc, redo, &caret)) return false;
        cui__ed_doc_sync(E, true);
        e->cursor = e->anchor = CUI_CLAMP(caret, 0, E->len);
        e->last_edit = 0;
        return true;
    }
    if (redo ? h->pos >= h->n : h->pos <= 0) return false;
    int g = h->r[redo ? h->pos : h->pos - 1].group, i = h->pos, len = E->len, most = len;
    while (redo ? i < h->n && h->r[i].group == g : i > 0 && h->r[i - 1].group == g) {   /* it fits all the way */
        const cui__ed_rec *q = &h->r[redo ? i++ : --i];
        len += redo ? q->ins_n - q->del_n : q->del_n - q->ins_n;
        most = CUI_MAX(most, len);
    }
    if ((size_t)most + 1 > E->cap) { E->refused = true; return false; }
    int caret = 0;
    while (redo ? h->pos < h->n && h->r[h->pos].group == g : h->pos > 0 && h->r[h->pos - 1].group == g) {
        const cui__ed_rec *q = &h->r[redo ? h->pos++ : --h->pos];
        if (redo) { cui__ed_splice(E, q->at, q->at + q->del_n, cui__ed_rec_ins(q), q->ins_n); caret = q->at + q->ins_n; }
        else { cui__ed_splice(E, q->at, q->at + q->ins_n, q->data, q->del_n); caret = q->caret; }
    }
    e->cursor = e->anchor = CUI_CLAMP(caret, 0, E->len);
    e->last_edit = 0;
    return true;
}

/* Edits this big keep the caller's text as the record's inserted bytes instead of copying it. */
#define CUI__ED_KEEP_BYTES 65536

/* Replace [a, b) with t[0, n). An edit that does not fit in the buffer is refused whole and
 * reported; the caret lands after the new text. Carriage returns are left out. *own is t when
 * the caller gave its own allocation: it may be changed in place and, for a big edit, becomes
 * the undo record's (then *own is NULL: the caller has nothing to free). */
static bool cui__ed_replace_x(cui__ed *E, int a, int b, const char *t, int n, int kind, char **own) {
    int *lb = E->hint_lb;   /* the line breaks of t, when known: the document takes them with t */
    E->hint_lb = NULL;
    if (E->ro) { E->hint_nl = E->hint_cr = 0; free(lb); return false; }
    const char *cr = E->hint_cr == 1 ? NULL : cui__ed_find_byte(t, (size_t)n, '\r');
    E->hint_cr = 0;
    int m = cr ? n - (int)cui__ed_count_byte(cr, (size_t)(n - (int)(cr - t)), '\r') : n;
    if (E->doc) {   /* no capacity; the document keeps the undo step */
        int nlc = E->hint_nl - 1;
        E->hint_nl = 0;
        if (cr) { free(lb); lb = NULL; }   /* squeezed: the offsets are not those of t any more */
        if (m == 0 && b == a) { free(lb); return false; }
        cui_ctx *ui = E->ui;
        cui__ed_state *st = E->st;
        cui_edit_state *e = &st->ed;
        if (cr) {   /* without carriage returns: squeezed in place in the caller's own copy, or copied */
            char *o;
            if (own && *own) o = *own;
            else { o = cui__frame_alloc(ui, (size_t)m + 1); memcpy(o, t, (size_t)(cr - t)); }
            char *w = o + (cr - t);
            for (const char *p = cr; p < t + n; p++) if (*p != '\r') *w++ = *p;
            t = o;
        }
        unsigned rev = cui_text_doc_revision(E->doc);
        bool merge = ui->time - e->last_edit < 1.0 && kind == e->last_kind && kind != 3 && e->cursor == e->last_cursor &&
                     st->doc_mine == rev && st->doc_seen == rev;
        if (E->mjoin) merge = true;   /* several cursors: one step */
        if (st->ugroup) {   /* an open undo group: its edits after the first join its step */
            if (st->ugroup_on && cui_text_doc_can_undo(E->doc)) merge = true;
            st->ugroup_on = true;
        }
        e->last_edit = ui->time;
        e->last_kind = kind;
        char *give = own && *own && t == *own && m >= CUI__ED_KEEP_BYTES ? *own : NULL;   /* a big text of the caller's own: the document takes it */
        if (give) *own = NULL;
        if (!give) { free(lb); lb = NULL; }
        if (!cui__doc_edit(E->doc, a, b, t, m, give, NULL, NULL, e->cursor, merge, lb, nlc)) { E->refused = true; return false; }
        cui__ed_doc_sync(E, true);
        st->doc_mine = cui_text_doc_revision(E->doc);
        e->cursor = e->anchor = e->last_cursor = a + m;
        E->changed = E->reveal = true;
        st->pref_col = -1;
        st->aff_pos = -1;
        return true;
    }
    free(lb);   /* a buffer finds them as it copies the text in */
    if ((size_t)(E->len - (b - a) + m) + 1 > E->cap) { E->refused = true; E->hint_nl = 0; return false; }
    if (m == 0 && b == a) { E->hint_nl = 0; return false; }
    if (cr && own && *own) {   /* squeezed in place */
        char *o = *own + (cr - t);
        for (const char *p = cr; p < t + n; p++) if (*p != '\r') *o++ = *p;
        cr = NULL;
    }
    cui_edit_state *e = &E->st->ed;
    bool keep = own && *own && m >= CUI__ED_KEEP_BYTES;
    char *ins = cui__ed_record(E, a, b, m, kind, keep ? *own : NULL);
    if (!keep) {   /* the new bytes go in the record, without carriage returns */
        if (!cr) memcpy(ins, t, (size_t)m);
        else { char *o = ins; for (int i = 0; i < n; i++) if (t[i] != '\r') *o++ = t[i]; }
    }
    cui__ed_splice(E, a, b, keep ? *own : ins, m);
    if (keep) *own = NULL;
    e->cursor = e->anchor = e->last_cursor = a + m;
    E->changed = E->reveal = true;
    E->st->pref_col = -1;
    E->st->aff_pos = -1;
    return true;
}
static bool cui__ed_replace(cui__ed *E, int a, int b, const char *t, int n, int kind) {
    return cui__ed_replace_x(E, a, b, t, n, kind, NULL);
}

/* Replace [a, b) with a prepared text (taken): on a document O(pieces), its bytes never read here; on a
 * buffer they are copied in, as any edit's. The caret lands after the new text. */
static bool cui__ed_replace_prepared(cui__ed *E, int a, int b, cui_text_prepared *t) {
    if (E->ro) { cui_text_prepared_free(t); return false; }
    if (!E->doc) {
        int n, *nl, nn;
        void (*release)(char *, void *);
        void *user;
        if (cui__prepared_adopted(t, &release, &user)) {   /* shared bytes, carriage returns kept: copied in, then given back */
            char *p = cui__prepared_take(t, &n, &nl, &nn, NULL, NULL);
            free(nl);
            bool ok = cui__ed_replace_x(E, a, b, p, n, 3, NULL);
            release(p, user);
            return ok;
        }
        char *own = cui__prepared_take(t, &n, &nl, &nn, NULL, NULL);
        free(nl);
        E->hint_cr = 1; E->hint_nl = nn + 1;   /* no carriage returns left; its line breaks counted */
        bool ok = cui__ed_replace_x(E, a, b, own, n, 3, &own);
        free(own);
        return ok;
    }
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    int m = cui_text_prepared_length(t);
    e->last_edit = E->ui->time;
    e->last_kind = 3;
    if (!cui__doc_edit_prepared(E->doc, a, b, t, e->cursor)) { if (m || b > a) E->refused = true; return false; }
    cui__ed_doc_sync(E, true);
    st->doc_mine = cui_text_doc_revision(E->doc);
    e->cursor = e->anchor = e->last_cursor = a + m;
    E->changed = E->reveal = true;
    st->pref_col = -1;
    st->aff_pos = -1;
    return true;
}

static void cui__ed_move(cui__ed *E, int to, bool extend) {
    cui_edit_state *e = &E->st->ed;
    e->cursor = CUI_CLAMP(to, 0, E->len);
    if (!extend) e->anchor = e->cursor;
    E->reveal = true;
    E->st->aff_pos = -1;
}

static int cui__ed_class(unsigned char c) { return cui__edit_is_word(c) ? 1 : (c == ' ' || c == '\t') ? 2 : 3; }

/* The word, space run or symbol at pos (double-click). */
/* code points and words through cui__ed_ch, for the arrows, Backspace and Delete in either mode */
static int cui__ed_prev(const cui__ed *E, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)cui__ed_ch(E, pos) & 0xC0) == 0x80) pos--;
    return pos;
}
static int cui__ed_next(const cui__ed *E, int pos) {
    if (pos >= E->len) return E->len;
    pos++;
    while (pos < E->len && ((unsigned char)cui__ed_ch(E, pos) & 0xC0) == 0x80) pos++;
    return pos;
}
static int cui__ed_word_left(const cui__ed *E, int pos) {
    while (pos > 0 && !cui__edit_is_word((unsigned char)cui__ed_ch(E, pos - 1))) pos--;
    while (pos > 0 && cui__edit_is_word((unsigned char)cui__ed_ch(E, pos - 1))) pos--;
    return pos;
}
static int cui__ed_word_right(const cui__ed *E, int pos) {
    while (pos < E->len && !cui__edit_is_word((unsigned char)cui__ed_ch(E, pos))) pos++;
    while (pos < E->len && cui__edit_is_word((unsigned char)cui__ed_ch(E, pos))) pos++;
    return pos;
}

/* The word, space run or symbol at pos (double-click). */
static void cui__ed_word_at(const cui__ed *E, int pos, int *a, int *b) {
    int line = cui__ed_line_of(E, pos), ls, le;
    const char *s = cui__ed_line(E, line, &ls, &le);
    int at = pos;
    if (at >= le) at = pos - 1;
    if (at < ls) { *a = *b = pos; return; }
    int k = cui__ed_class((unsigned char)s[at]);
    if (k == 3) { *a = at; *b = cui__utf8_next(s, le, at); return; }
    int i = at, j = at;
    while (i > ls && cui__ed_class((unsigned char)s[i - 1]) == k) i--;
    while (j < le && cui__ed_class((unsigned char)s[j]) == k) j++;
    *a = i; *b = j;
}

/* The whole line at pos, with its newline (triple-click, the gutter). */
static void cui__ed_line_at(const cui__ed *E, int pos, int *a, int *b) {
    int line = cui__ed_line_of(E, pos);
    *a = cui__ed_ls(E, line);
    *b = CUI_MIN(cui__ed_ls(E, line + 1), E->len);
}

/* ---- brackets ---- */

static int cui__ed_partner(char c, int *dir) {
    switch (c) {
    case '(': *dir = 1; return ')';
    case '[': *dir = 1; return ']';
    case '{': *dir = 1; return '}';
    case ')': *dir = -1; return '(';
    case ']': *dir = -1; return '[';
    case '}': *dir = -1; return '{';
    default: return 0;
    }
}

#define CUI__ED_BRACKET_REACH (1 << 20)   /* a partner further than this is not looked for: the walk is a byte loop */

static int cui__ed_match(const cui__ed *E, int at) {
    char self = cui__ed_ch(E, at);
    int dir = 0, other = cui__ed_partner(self, &dir), depth = 0;
    int lo = CUI_MAX(0, at - CUI__ED_BRACKET_REACH), hi = CUI_MIN(E->len, at + CUI__ED_BRACKET_REACH);
    for (int i = at; i >= lo && i < hi;) {   /* a piece at a time */
        int cs, ce;
        const char *s = cui__ed_chunk(E, i, &cs, &ce);
        int stop = dir > 0 ? CUI_MIN(ce, hi) : CUI_MAX(cs, lo) - 1;
        for (; i != stop; i += dir) {
            if (s[i] == self) depth++;
            else if (s[i] == other && --depth == 0) return i;
        }
    }
    return -1;
}

/* The bracket beside the caret (before it first) and its partner. An unmatched bracket
 * reads to the end of the text, so the answer is kept until the caret or the text changes. */
static void cui__ed_brackets(const cui__ed *E, int caret, int *a, int *b) {
    cui__ed_state *st = E->st;
    if (st->br_ok && st->br_gen == st->gen && st->br_at == caret) { *a = st->br_a; *b = st->br_b; return; }
    int dir;
    *a = *b = -1;
    for (int k = 0; k < 2; k++) {
        int at = k == 0 ? caret - 1 : caret;
        if (at < 0 || at >= E->len || !cui__ed_partner(cui__ed_ch(E, at), &dir)) continue;
        int m = cui__ed_match(E, at);
        if (m >= 0) { *a = at; *b = m; break; }
    }
    st->br_ok = true; st->br_gen = st->gen; st->br_at = caret; st->br_a = *a; st->br_b = *b;
}

/* ---- find ---- */

/* what to look for: the text or the pattern, and the three toggles */
struct cui__ed_q { const char *q; int qn; bool cs, word, rx; };

static cui__ed_q cui__ed_q_of(const cui__ed_state *st) {
    cui__ed_q Q = { st->query, (int)strlen(st->query), st->f_case, st->f_word, st->f_rx };
    return Q;
}

/* why a pattern does not compile (it then finds nothing), or NULL */
static const char *cui__ed_q_bad(const cui__ed_q *Q) {
    const char *err = NULL;
    if (Q->rx && Q->qn > 0 && cui_regex_search(Q->q, 0, "", 0, 0, NULL, &err) < 0) return err ? err : "Invalid pattern";
    return NULL;
}

static bool cui__ed_hit(const cui__ed_q *Q, const char *s, int i) {
    if (Q->cs) return memcmp(s + i, Q->q, (size_t)Q->qn) == 0;
    for (int k = 0; k < Q->qn; k++) if (cui__ascii_lower((unsigned char)s[i + k]) != cui__ascii_lower((unsigned char)Q->q[k])) return false;
    return true;
}

/* the first place in s[p, lim) the text's first byte is, in either case unless matching case; lim when none */
static int cui__ed_q_scan(const cui__ed_q *Q, const char *s, int p, int lim) {
    if (p >= lim) return lim;
    int lo = cui__ascii_lower((unsigned char)Q->q[0]), up = lo >= 'a' && lo <= 'z' ? lo - 32 : lo;
    if (Q->cs || lo == up) {
        const char *f = cui__ed_find_byte(s + p, (size_t)(lim - p), Q->q[0]);
        return f ? (int)(f - s) : lim;
    }
    const char *f = cui__ed_find_byte(s + p, (size_t)(lim - p), (char)lo);
    int stop = f ? (int)(f - s) : lim;
    const char *g = cui__ed_find_byte(s + p, (size_t)(stop - p), (char)up);
    return g ? (int)(g - s) : stop;
}

/* The first match in the line [ls, le) that starts at or after `from`: 1 and its bytes
 * [*a, *b), and for a pattern its groups in `m` (as offsets into s); 0 for none, -1 for a
 * pattern that does not compile or backtracks too much. Matches never span lines. */
static int cui__ed_q_line(const cui__ed_q *Q, const char *s, int ls, int le, int from, int *a, int *b, cui_regex_match *m) {
    if (Q->qn <= 0) return 0;
    for (int p = CUI_MAX(from, ls); p <= le;) {
        int x, y;
        if (Q->rx) {
            cui_regex_match M;
            int r = cui_regex_search(Q->q, Q->cs ? 0 : CUI_REGEX_ICASE, s + ls, le - ls, p - ls, &M, NULL);
            if (r < 0) return -1;
            if (r == 0) return 0;
            x = ls + M.start; y = ls + M.end;
            if (y == x) { p = x + 1; continue; }   /* an empty match is not one */
            if (m) {
                *m = M;
                m->start = x; m->end = y;
                for (int g = 0; g <= M.groups; g++)
                    if (M.group_start[g] >= 0) { m->group_start[g] += ls; m->group_end[g] += ls; }
            }
        } else {
            if (p + Q->qn > le) return 0;
            p = cui__ed_q_scan(Q, s, p, le - Q->qn + 1);
            if (p + Q->qn > le) return 0;
            if (!cui__ed_hit(Q, s, p)) { p++; continue; }
            x = p; y = p + Q->qn;
        }
        if (Q->word && ((x > ls && cui__edit_is_word((unsigned char)s[x]) && cui__edit_is_word((unsigned char)s[x - 1])) ||
                        (y < le && cui__edit_is_word((unsigned char)s[y - 1]) && cui__edit_is_word((unsigned char)s[y])))) { p = x + 1; continue; }
        *a = x; *b = y;
        return 1;
    }
    return 0;
}

/* The last match in a line that starts before `limit`. */
static int cui__ed_q_last(const cui__ed_q *Q, const char *s, int ls, int le, int limit, int *a, int *b) {
    int found = 0;
    for (int p = ls;;) {
        int x, y, r = cui__ed_q_line(Q, s, ls, le, p, &x, &y, NULL);
        if (r < 0) return -1;
        if (r == 0 || x >= limit) return found;
        *a = x; *b = y; found = 1;
        p = x + 1;
    }
}

/* First match at or after from (dir > 0), or last one before from (dir < 0), wrapping
 * around the ends: 1 with the match, 0 for none, -1 for a bad pattern. */
static int cui__ed_find(const cui__ed *E, const cui__ed_q *Q, int from, int dir, int *a, int *b, cui_regex_match *m) {
    if (Q->qn <= 0) return 0;
    from = CUI_CLAMP(from, 0, E->len);
    int fline = cui__ed_line_of(E, from), fl = cui__ed_ls(E, fline), fle = cui__ed_end(E, fline);
    if (dir > 0) {
        for (int pass = 0; pass < 2; pass++) {
            int stop = pass ? fle : E->len, ls, le, r = 0;
            cui__ed_lw w = cui__ed_lw_at(E, pass ? 0 : fl);
            for (const char *s; (s = cui__ed_lw_next(&w, &ls, &le)) != NULL;) {
                r = cui__ed_q_line(Q, s, ls, le, pass ? 0 : from, a, b, m);
                if (r || le >= stop) break;
            }
            cui__ed_lw_done(&w);
            if (r) return r;
        }
        return 0;
    }
    for (int pass = 0; pass < 2; pass++) {
        int limit = pass ? E->len + 1 : from;
        for (int line = pass ? E->nl - 1 : fline;; line--) {
            int ls, le;
            const char *s = cui__ed_line(E, line, &ls, &le);
            int r = cui__ed_q_last(Q, s, ls, le, limit, a, b);
            if (r) {
                if (r > 0 && m) cui__ed_q_line(Q, s, ls, le, *a, a, b, m);
                return r;
            }
            if (line <= (pass ? fline : 0)) break;
        }
    }
    return 0;
}

/* ---- the match count (cui__ed_fc) ---- */

#define CUI__ED_FC_BLOCK (256 * 1024)   /* bytes of text in a count block, about */
#define CUI__ED_FC_FRAME (1 << 20)      /* bytes counted in a frame, at most (a pattern: a quarter): about 3 ms on a laptop CPU */

static bool cui__ed_fc_same(const cui__ed_fc *fc, const cui__ed_q *Q) {
    return fc->on && fc->cs == Q->cs && fc->word == Q->word && fc->rx == Q->rx && (int)strlen(fc->q) == Q->qn && !memcmp(fc->q, Q->q, (size_t)Q->qn);
}

/* the block holding byte x (the last one at or past the end) */
static int cui__ed_fc_block(const cui__ed_fc *fc, int x) {
    int lo = 0, hi = fc->n - 1;
    while (lo < hi) { int m = (lo + hi) / 2; if (fc->b[m].end > x) hi = m; else lo = m + 1; }
    return lo;
}

/* Bytes [a, b0) became [a, b1): the blocks it touched (and the one before, whose last line it may
 * have joined) become one block to count again; those after it move. */
static void cui__ed_fc_splice(cui__ed_fc *fc, int a, int b0, int b1) {
    if (!fc->on || fc->n == 0) return;
    int i0 = cui__ed_fc_block(fc, CUI_MAX(a - 1, 0)), i1 = cui__ed_fc_block(fc, b0), delta = b1 - b0;
    fc->b[i0].end = fc->b[i1].end + delta;
    fc->b[i0].count = -1;
    memmove(fc->b + i0 + 1, fc->b + i1 + 1, sizeof *fc->b * (size_t)(fc->n - i1 - 1));
    fc->n -= i1 - i0;
    for (int i = i0 + 1; i < fc->n; i++) fc->b[i].end += delta;
    fc->done = false;
    fc->ver++;
}

/* Counts the blocks not counted yet, about `budget` bytes of them; a big block is cut into
 * blocks of about CUI__ED_FC_BLOCK as it is counted. */
static void cui__ed_fc_run(const cui__ed *E, cui__ed_fc *fc, const cui__ed_q *Q, int budget) {
    int spent = 0;
    for (int i = 0; i < fc->n && spent < budget; i++) {
        if (fc->b[i].count >= 0) continue;
        int start = i ? fc->b[i - 1].end : 0, end = fc->b[i].end, cnt = 0, cut = -1, ls, le;
        cui__ed_lw w = cui__ed_lw_at(E, start);
        while (w.pos < end) {
            const char *s = cui__ed_lw_next(&w, &ls, &le);
            if (!s) break;
            for (int p = ls, a, b; cui__ed_q_line(Q, s, ls, le, p, &a, &b, NULL) > 0; p = b) cnt++;
            if (w.pos - start >= CUI__ED_FC_BLOCK && w.pos < end) { cut = w.pos; break; }
        }
        cui__ed_lw_done(&w);
        if (cut >= 0) {   /* the rest is a block of its own, counted next */
            CUI__GROW(E->ui, fc->b, fc->n, fc->cap, 1);
            memmove(fc->b + i + 2, fc->b + i + 1, sizeof *fc->b * (size_t)(fc->n - i - 1));
            fc->n++;
            fc->b[i + 1].end = end; fc->b[i + 1].count = -1;
            fc->b[i].end = cut;
        }
        fc->b[i].count = cnt;
        spent += fc->b[i].end - start;
        fc->ver++;
    }
    fc->total = 0; fc->done = true;
    for (int i = 0; i < fc->n; i++) { if (fc->b[i].count >= 0) fc->total += fc->b[i].count; else fc->done = false; }
}

/* The matches of the whole text, the number of them before s0, and whether one is [s0, s1).
 * Kept between frames and patched by edits; a big text is counted over a few frames (*partial
 * says the count is still growing). */
static int cui__ed_count(cui__ed *E, const cui__ed_q *Q, int s0, int s1, int *index, bool *on, bool *partial) {
    cui__ed_fc *fc = &E->st->fc;
    *index = 0; *on = false; *partial = false;
    if (Q->qn <= 0 || cui__ed_q_bad(Q)) { fc->on = false; return 0; }
    if (!cui__ed_fc_same(fc, Q)) {
        snprintf(fc->q, sizeof fc->q, "%.*s", Q->qn, Q->q);
        fc->cs = Q->cs; fc->word = Q->word; fc->rx = Q->rx; fc->on = true;
        CUI__GROW(E->ui, fc->b, 0, fc->cap, 1);
        fc->n = 1; fc->b[0].end = E->len; fc->b[0].count = -1;
        fc->done = false; fc->ver++;
    }
    if (!fc->done && !cui__ed_cjob_step(E, Q)) cui__ed_fc_run(E, fc, Q, Q->rx ? CUI__ED_FC_FRAME / 4 : CUI__ED_FC_FRAME);
    if (!fc->done) { *partial = true; if (E->st->cjob) cui__wakeup_after(E->ui, 1.0f / 60.0f); else cui_request_redraw(E->ui); }
    int k = cui__ed_fc_block(fc, s0);
    if (fc->iver == fc->ver && fc->is0 == s0 && fc->is1 == s1) { *index = fc->index; *on = fc->ion; return fc->total; }
    int idx = 0;
    bool counted = true;
    for (int i = 0; i <= k; i++) { if (fc->b[i].count < 0) counted = false; else if (i < k) idx += fc->b[i].count; }
    if (!counted) return fc->total;
    int ls, le;
    cui__ed_lw w = cui__ed_lw_at(E, k ? fc->b[k - 1].end : 0);
    while (w.pos <= s0) {   /* the lines of s0's block up to its line */
        const char *s = cui__ed_lw_next(&w, &ls, &le);
        if (!s) break;
        for (int p = ls, a, b; cui__ed_q_line(Q, s, ls, le, p, &a, &b, NULL) > 0; p = b) {
            if (a < s0) idx++;
            else if (a == s0 && b == s1) *on = true;
        }
    }
    cui__ed_lw_done(&w);
    *index = idx;
    fc->iver = fc->ver; fc->is0 = s0; fc->is1 = s1; fc->index = idx; fc->ion = *on;
    return fc->total;
}

/* cui__ed_find's first pass, only as far as about lim bytes from `from` (no wrapping): 1 and the match, 0 none there,
 * -1 a bad pattern */
static int cui__ed_find_near(const cui__ed *E, const cui__ed_q *Q, int from, int dir, int lim, int *a, int *b) {
    from = CUI_CLAMP(from, 0, E->len);
    int fline = cui__ed_line_of(E, from), r = 0, ls, le;
    if (dir > 0) {
        cui__ed_lw w = cui__ed_lw_at(E, cui__ed_ls(E, fline));
        for (const char *s; (s = cui__ed_lw_next(&w, &ls, &le)) != NULL;)
            if ((r = cui__ed_q_line(Q, s, ls, le, from, a, b, NULL)) != 0 || le >= E->len || le - from >= lim) break;
        cui__ed_lw_done(&w);
        return r;
    }
    for (int line = fline; line >= 0; line--) {
        const char *s = cui__ed_line(E, line, &ls, &le);
        if ((r = cui__ed_q_last(Q, s, ls, le, from, a, b)) != 0 || from - ls >= lim) break;
    }
    return r;
}

/* Selects the next match from `from` (dir > 0) or the one before it. On a big document only about cui__ed_find_bytes
 * around it are searched here; when no match is there the rest goes to a job (cui__ed_fjob_start), whose match is
 * selected when it is done, so a query with no match in 100 MB costs a frame no more than a match close by. */
static bool cui__ed_find_go(cui__ed *E, int from, int dir) {
    cui__ed_q Q = cui__ed_q_of(E->st);
    int a, b;
    cui__ed_job_drop(&E->st->fjob);   /* a search still at work is for an older query or place */
    if (E->doc && E->len > cui__ed_find_bytes && Q.qn > 0 && !cui__ed_q_bad(&Q)) {
        int r = cui__ed_find_near(E, &Q, from, dir, Q.rx ? cui__ed_find_bytes / 4 : cui__ed_find_bytes, &a, &b);
        if (r == 0) { cui__ed_fjob_start(E, &Q, from, dir); return false; }
        if (r < 0) return false;
    } else if (cui__ed_find(E, &Q, from, dir, &a, &b, NULL) <= 0) return false;
    E->st->ed.anchor = a;
    E->st->ed.cursor = b;
    E->reveal = E->center = true;
    E->st->pref_col = -1;
    return true;
}

/* The replacement for one match, written to out (NULL to measure); the length. With a
 * pattern, $0 and $& are the match, $1 to $9 its groups and $$ a dollar sign. */
static int cui__ed_expand(const cui__ed_q *Q, const char *with, const char *s, const cui_regex_match *m, char *out) {
    int n = 0;
    for (const char *w = with; *w; w++) {
        if (Q->rx && *w == '$' && w[1]) {
            int g = w[1] == '&' ? 0 : (w[1] >= '0' && w[1] <= '9') ? w[1] - '0' : -1;
            if (w[1] == '$') { if (out) out[n] = '$'; n++; w++; continue; }
            if (g >= 0) {
                w++;
                if (g <= m->groups && m->group_start[g] >= 0 && m->group_end[g] >= m->group_start[g]) {
                    int gn = m->group_end[g] - m->group_start[g];
                    if (out) memcpy(out + n, s + m->group_start[g], (size_t)gn);
                    n += gn;
                }
                continue;
            }
        }
        if (out) out[n] = *w;
        n++;
    }
    return n;
}

/* make room for `more` bytes in a growing malloc'd text; false when memory ran out */
static bool cui__ed_room(char **o, size_t *cap, size_t n, size_t more) {
    if (n + more + 1 <= *cap) return true;
    size_t c = CUI_MAX(*cap + *cap / 2, n + more + 1 + 4096);
    char *p = realloc(*o, c);
    if (!p) return false;
    *o = p; *cap = c;
    return true;
}

/* Every match replaced, from the first to the last, in one pass: the new text of that stretch in
 * *out (malloc'd), the stretch [*first, *last) and the number of matches. The text between
 * matches is copied line by line from where it lies (what follows the last match is copied too,
 * and cut off at the end). Returns the length, or -1 for a bad pattern (or no memory). */
static int cui__ed_rall(const cui__ed *E, const cui__ed_q *Q, const char *with, char **out, int *first, int *last, int *count) {
    int cnt = 0, ls, le;
    size_t n = 0, cap = 0, keep = 0;
    char *o = NULL;
    bool ok = true;
    cui__ed_lw w = cui__ed_lw_at(E, 0);
    for (const char *s; ok && (s = cui__ed_lw_next(&w, &ls, &le)) != NULL;) {
        int pos = ls;
        for (int p = ls, a, b; ok; p = b) {
            cui_regex_match m;
            int r = cui__ed_q_line(Q, s, ls, le, p, &a, &b, &m);
            if (r < 0) { ok = false; break; }
            if (r == 0) break;
            if (cnt == 0) { *first = a; pos = a; cap = (size_t)(E->len - a) + 4096; o = malloc(cap); if (!o) { ok = false; break; } }
            int gap = a - pos, x = cui__ed_expand(Q, with, s, &m, NULL);
            if (!cui__ed_room(&o, &cap, n, (size_t)(gap + x))) { ok = false; break; }
            memcpy(o + n, s + pos, (size_t)gap); n += (size_t)gap;
            n += (size_t)cui__ed_expand(Q, with, s, &m, o + n);
            pos = b; cnt++;
            keep = n; *last = b;
        }
        if (ok && cnt > 0) {   /* the rest of the line, up to the next match (or cut off) */
            if (!cui__ed_room(&o, &cap, n, (size_t)(le - pos) + 1)) { ok = false; break; }
            memcpy(o + n, s + pos, (size_t)(le - pos)); n += (size_t)(le - pos);
            if (le < E->len) o[n++] = '\n';
        }
    }
    cui__ed_lw_done(&w);
    if (!ok) { free(o); return -1; }
    *count = cnt;
    if (o && cap > keep + keep / 16 + 65536) { char *p = realloc(o, keep + 1); if (p) o = p; }   /* it may become the text: no spare room */
    if (o) o[keep] = 0;
    *out = o;
    return (int)keep;
}

/* Replace: the selected match (then on to the next), or when the selection is not a match,
 * just on to the next one. */
static CUI__COLD void cui__ed_replace_one(cui__ed *E, const char *with) {
    if (E->ro) return;
    cui__ed_q Q = cui__ed_q_of(E->st);
    cui_edit_state *e = &E->st->ed;
    int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor), a, b, ls, le;
    cui_regex_match m;
    memset(&m, 0, sizeof m);
    const char *s = cui__ed_line(E, cui__ed_line_of(E, s0), &ls, &le);
    if (s1 > s0 && s1 <= le && cui__ed_q_line(&Q, s, ls, le, s0, &a, &b, &m) == 1 && a == s0 && b == s1) {
        int n = cui__ed_expand(&Q, with, s, &m, NULL);
        char *t = cui__frame_alloc(E->ui, (size_t)n + 1);
        cui__ed_expand(&Q, with, s, &m, t);
        if (!cui__ed_replace(E, s0, s1, t, n, 3)) return;
        cui__ed_find_go(E, e->cursor, 1);
    } else cui__ed_find_go(E, s0, 1);
}

/* Replace all, as one undo step; if the result does not fit the buffer nothing changes. The new
 * text is the edit's own: a big one becomes the undo record's (or the document's) as it is. */
static CUI__COLD void cui__ed_replace_all(cui__ed *E, const char *with) {
    cui__ed_q Q = cui__ed_q_of(E->st);
    int first = 0, last = 0, cnt = 0;
    char *t = NULL;
    if (E->ro || Q.qn <= 0) return;
    if (E->doc && E->len >= cui__ed_rall_bytes) {   /* worked out on another thread, applied when done */
        if (!E->st->rjob && !cui__ed_q_bad(&Q)) cui__ed_rjob_start(E, &Q, with);
        return;
    }
    int n = cui__ed_rall(E, &Q, with, &t, &first, &last, &cnt);
    if (n >= 0 && cnt > 0) cui__ed_replace_x(E, first, last, t, n, 3, &t);
    free(t);
}

/* ---- indentation ---- */

/* Tab and Shift+Tab over the selected lines (or the caret's line). */
static void cui__ed_indent(cui__ed *E, bool out) {
    cui_edit_state *e = &E->st->ed;
    int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
    int l0 = cui__ed_line_of(E, s0), l1 = cui__ed_line_of(E, s1);
    if (s1 > s0 && l1 > l0 && s1 == cui__ed_ls(E, l1)) l1--;   /* a selection that ends at a line start leaves that line alone */
    int lines = l1 - l0 + 1, a = cui__ed_ls(E, l0), b = cui__ed_end(E, l1);
    int *start = cui__frame_alloc(E->ui, sizeof(int) * (size_t)lines * 2), *delta = start + lines;
    char *t = cui__frame_alloc(E->ui, (size_t)(b - a) + (size_t)lines * (size_t)E->tab + 1);
    const char *s = cui__ed_span(E, a, b);
    int n = 0, total = 0;
    for (int k = 0, next = a; k < lines; k++) {   /* the lines one after the other, through the span */
        int ls = next, i = ls;
        const char *nl = cui__ed_find_byte(s + ls, (size_t)(b - ls), '\n');
        int le = nl ? (int)(nl - s) : b;
        next = le + 1;
        start[k] = ls;
        delta[k] = 0;
        if (!out && le > ls) {
            if (E->use_tabs) t[n++] = '\t';
            else for (int j = 0; j < E->tab; j++) t[n++] = ' ';
            delta[k] = E->use_tabs ? 1 : E->tab;
        } else if (out) {
            if (i < le && s[i] == '\t') i++;
            else while (i < le && i - ls < E->tab && s[i] == ' ') i++;
            delta[k] = -(i - ls);
        }
        memcpy(t + n, s + i, (size_t)(le - i));
        n += le - i;
        if (k < lines - 1) t[n++] = '\n';
        total += delta[k];
    }
    bool any = false;
    for (int k = 0; k < lines; k++) any |= delta[k] != 0;
    if (!any) return;
    int c0 = e->cursor, a0 = e->anchor;
    if (!cui__ed_replace(E, a, b, t, n, 3)) return;
    /* keep the selection on the same text */
    int map[2], src[2] = { c0, a0 };
    for (int m = 0; m < 2; m++) {
        int p = src[m];
        if (p < a) { map[m] = p; continue; }
        if (p > b) { map[m] = p + total; continue; }
        int k = lines - 1, before = 0;
        while (k > 0 && start[k] > p) k--;
        for (int j = 0; j < k; j++) before += delta[j];
        int own = out ? -CUI_MIN(-delta[k], p - start[k]) : (p > start[k] ? delta[k] : 0);
        map[m] = p + before + own;
    }
    e->cursor = e->last_cursor = map[0];
    e->anchor = map[1];
}

/* A markdown list item on line [ls, le): `pre` is where the marker starts (after the
 * indentation and any `>` quote), `mark` the end of the marker and its space, `content` where
 * the text starts (after a task box), `num` the number of an ordered item or -1. */
typedef struct { int pre, mark, content, num; char delim; bool task; } cui__ed_mdi;
static bool cui__ed_md_item(const char *s, int ls, int le, cui__ed_mdi *it) {
    int i = ls;
    for (;;) {
        while (i < le && cui__ed_ws(s[i])) i++;
        if (i < le && s[i] == '>') i++; else break;
    }
    it->pre = i; it->num = -1; it->delim = 0; it->task = false;
    if (i + 1 < le && (s[i] == '-' || s[i] == '*' || s[i] == '+') && s[i + 1] == ' ') it->mark = i + 2;
    else {
        int j = i, v = 0;
        while (j < le && j - i < 9 && s[j] >= '0' && s[j] <= '9') v = v * 10 + (s[j++] - '0');
        if (j == i || j + 1 >= le || (s[j] != '.' && s[j] != ')') || s[j + 1] != ' ') return false;
        it->num = v; it->delim = s[j]; it->mark = j + 2;
    }
    it->content = it->mark;
    int m = it->mark;
    if (m + 2 < le && s[m] == '[' && (s[m + 1] == ' ' || s[m + 1] == 'x' || s[m + 1] == 'X') && s[m + 2] == ']' && (m + 3 == le || s[m + 3] == ' ')) {
        it->task = true;
        it->content = m + 3 < le ? m + 4 : m + 3;
    }
    return true;
}

/* Enter in a markdown list: the next item (numbers count on, a task starts unchecked), or,
 * on an empty item, the marker goes. False: not a list line, or the caret is before the text. */
static bool cui__ed_md_newline(cui__ed *E) {
    cui_edit_state *e = &E->st->ed;
    int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
    int ls, le;
    const char *s = cui__ed_line(E, cui__ed_line_of(E, s0), &ls, &le);
    cui__ed_mdi it;
    if (!cui__ed_md_item(s, ls, le, &it) || s0 < it.content) return false;
    if (s0 == s1) {
        int k = it.content;
        while (k < le && cui__ed_ws(s[k])) k++;
        if (k == le) {   /* an empty item: end the list, keep a quote's prefix */
            int keep = 0;
            for (int i = ls; i < it.pre; i++) if (s[i] == '>') keep = it.pre - ls;
            if (!cui__ed_replace(E, ls, le, s + ls, keep, 3)) return false;
            e->cursor = e->anchor = e->last_cursor = ls + keep;
            return true;
        }
    }
    int pre = it.pre - ls;
    char *t = cui__frame_alloc(E->ui, (size_t)pre + 32);
    int n = 0;
    t[n++] = '\n';
    memcpy(t + n, s + ls, (size_t)pre); n += pre;
    if (it.num >= 0) n += snprintf(t + n, 24, "%d%c ", it.num + 1, it.delim);
    else { memcpy(t + n, s + it.pre, 2); n += 2; }
    if (it.task) { memcpy(t + n, "[ ] ", 4); n += 4; }
    if (!cui__ed_replace(E, s0, s1, t, n, 3)) return false;
    e->cursor = e->anchor = e->last_cursor = s0 + n;
    return true;
}

/* Enter: a new line at the indentation of this one, a level deeper after an
 * opening brace (C-like languages) or a colon (Python); between a pair of
 * braces the closing one moves down a line of its own. */
static void cui__ed_newline(cui__ed *E, int lang_kind) {
    if (lang_kind == 3 && cui__ed_md_newline(E)) return;
    cui_edit_state *e = &E->st->ed;
    int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
    int line = cui__ed_line_of(E, s0), ls = cui__ed_ls(E, line);
    int ind_end = CUI_MIN(cui__ed_first_text(E, line), s0);
    int k = s0;
    while (k > ls && (cui__ed_ch(E, k - 1) == ' ' || cui__ed_ch(E, k - 1) == '\t')) k--;
    char before = k > ls ? cui__ed_ch(E, k - 1) : 0;
    bool deeper = (lang_kind == 1 && (before == '{' || before == '[' || before == '(')) || (lang_kind == 2 && before == ':');
    int j = s1;
    while (j < E->len && (cui__ed_ch(E, j) == ' ' || cui__ed_ch(E, j) == '\t')) j++;
    char after = j < E->len ? cui__ed_ch(E, j) : 0;
    bool split = lang_kind == 1 && ((before == '{' && after == '}') || (before == '[' && after == ']') || (before == '(' && after == ')'));
    int ind = ind_end - ls, unit = E->use_tabs ? 1 : E->tab;
    char *t = cui__frame_alloc(E->ui, (size_t)(ind * 2 + unit + 3));
    int n = 0;
    t[n++] = '\n';
    cui__ed_read(E, ls, ls + ind, t + n); n += ind;
    if (deeper) { if (E->use_tabs) t[n++] = '\t'; else for (int i = 0; i < unit; i++) t[n++] = ' '; }
    int caret = n;
    if (split) { t[n++] = '\n'; cui__ed_read(E, ls, ls + ind, t + n); n += ind; }
    if (!cui__ed_replace(E, s0, split ? j : s1, t, n, 3)) return;
    e->cursor = e->anchor = e->last_cursor = s0 + caret;
}

/* Typing: replaces the selection. A closing brace typed on a line of only
 * indentation steps back a level. */
static void cui__ed_type(cui__ed *E, const char *text, int n, int lang_kind) {
    cui_edit_state *e = &E->st->ed;
    int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
    if (lang_kind == 1 && n == 1 && (text[0] == '}' || text[0] == ']' || text[0] == ')') && s0 == s1) {
        int line = cui__ed_line_of(E, s0), ls = cui__ed_ls(E, line);
        if (cui__ed_first_text(E, line) == s0 && s0 > ls && text[0] == '}') {
            int i = s0;
            if (cui__ed_ch(E, i - 1) == '\t') i--;
            else while (i > ls && s0 - i < E->tab && cui__ed_ch(E, i - 1) == ' ') i--;
            char *t = cui__frame_alloc(E->ui, (size_t)(i - ls) + 2);
            cui__ed_read(E, ls, i, t);
            t[i - ls] = '}';
            cui__ed_replace(E, ls, s0, t, i - ls + 1, 1);
            return;
        }
    }
    cui__ed_replace(E, s0, s1, text, n, s1 > s0 ? 3 : 1);
}

/* Whether a block comment is open after s[i, e) when one was open before
 * (in): a quick scan that follows the tokenizer (strings end at the line
 * end; a line without a '/' cannot open one). */
static bool cui__ed_scan_line(const cui__lang *L, const char *s, int i, int e, bool in) {
    if (!in && !memchr(s + i, '/', (size_t)(e - i))) return false;
    size_t lc = L->line_comment ? strlen(L->line_comment) : 0;
    while (i < e) {
        if (in) {
            while (i < e && !(s[i] == '*' && i + 1 < e && s[i + 1] == '/')) i++;
            if (i < e) { i += 2; in = false; }
            continue;
        }
        char c = s[i];
        if (lc && (size_t)(e - i) >= lc && strncmp(s + i, L->line_comment, lc) == 0) break;
        if (c == '/' && i + 1 < e && s[i + 1] == '*') { in = true; continue; }
        if (c == '"' || c == '\'' || (c == '`' && L->backtick)) {
            i++;
            while (i < e && s[i] != c) { if (s[i] == '\\' && i + 1 < e) i++; i++; }
            if (i < e) i++;
            continue;
        }
        i++;
    }
    return in;
}

/* The state after one line s[a, e), from the state before it. */
static int cui__ed_state_step(const cui__lang *L, const char *s, int a, int e, int state) {
    if (L->multi) { cui__tokenize_st(L, s + a, e - a, &state, NULL, 0); return state; }
    return cui__ed_scan_line(L, s, a, e, state != 0);
}

/* ---- work on another thread ----
 * Two things can take long on a big text: the line states down to the view after an edit far above
 * it (or a jump to the end of a fresh file), and Replace all. Each runs as a job on a thread of its
 * own, over text that cannot change under it: a snapshot of the document (of just the stretch it
 * reads), or a copy of that stretch of the buffer. A job touches nothing of the editor and nothing
 * of the context: it reads its own copy of what it needs and writes its own results. The editor
 * looks at it in each frame, takes its result if the text is still the one it was for (or the part
 * of it that still is) and drops it otherwise; meanwhile the frame asks to be drawn again shortly.
 * Both hold a reference: an editor freed while its job runs only tells it to stop, and the last one
 * to let go frees it. Where no thread can be started (WebAssembly without threads), the job runs at
 * once, as the work did before. */

/* line states found on the UI thread in a frame, in bytes of text, before the rest goes to a job */
int cui__ed_sync_bytes = 256 * 1024;
/* a document at least this long works out Replace all on another thread */
int cui__ed_rall_bytes = 1 << 20;
/* a document with more than this many bytes still to count has its find bar's matches counted on another thread */
int cui__ed_count_bytes = 1 << 20;
/* bytes of a buffer a job for line states copies, at most (more: another job after it) */
int cui__ed_copy_bytes = 8 << 20;
/* a document longer than this has the find bar search this many bytes from the caret in the frame, the rest on another thread */
int cui__ed_find_bytes = 1 << 20;
#define CUI__ED_PART_MIN 4096         /* text between matches shorter than this is copied, not pointed at */

typedef struct { int s, e, count; } cui__ed_fb3;   /* a counted block: its bytes and matches */
struct cui__ed_job {
    volatile long refs, cancel, done, progress;
    int kind;                         /* 1 line states, 2 replace all, 3 the match count, 4 the find bar's search */
    cui_text_snap *snap;              /* the text it reads: a snapshot of the document's [ta, tb), */
    char *copy;                       /* or a copy of the buffer's (copy[0] is byte ta) */
    int ta, tb;
    /* line states */
    cui__lang L;
    int v, n, state0;                 /* lines [v, v + n), the state before line v */
    int *out, got;                    /* out[i]: the state before line v + 1 + i, for i < got */
    int klo, khi, *kept;              /* the states kept from before an edit (see cui__ed_mc), before lines [klo, khi) */
    bool conv;                        /* it stopped where its states met the kept ones (after line v + got - 1) */
    unsigned epoch;
    /* replace all */
    char q[128], with[128];
    int qn; bool cs, word, rx;
    unsigned rev, serial;             /* the document's revision and serial it is for */
    cui__tpart *parts; int np, pcap;  /* [first, last) becomes these */
    char *r; int rn, rcap;            /* the bytes the parts take from */
    int *rnl, rnn;                    /* r's line breaks */
    int first, last, count, newlen;
    int err;                          /* 1 a pattern that failed, 2 stopped, 3 no memory */
    /* the match count: the blocks [cr[2i], cr[2i + 1]) to count (whole lines, as the find bar's cui__ed_fc), and what came out */
    int *cr, ncr;
    cui__ed_fb3 *res; int nres, rescap;
    /* the find bar's search (kind 4): from `from` in direction dir over text of tlen bytes (from's line is [fl, fle]),
     * the selection [sa, sc] it began at, and the match found (found 1) [fa, fb) */
    int from, dir, fl, fle, tlen, sa, sc, fa, fb, found;
};

static long cui__ed_atomic(volatile long *p, long add) {   /* the value after adding (0: a read) */
#if defined(_MSC_VER)
    return _InterlockedExchangeAdd(p, add) + add;
#else
    return __atomic_add_fetch(p, add, __ATOMIC_ACQ_REL);
#endif
}

static void cui__ed_job_release(cui__ed_job *J) {
    if (!J || cui__ed_atomic(&J->refs, -1) != 0) return;
    cui_text_snap_free(J->snap);
    free(J->copy); free(J->out); free(J->kept); free(J->parts); free(J->r); free(J->rnl); free(J->cr); free(J->res);
    free(J);
}

/* the editor lets go of a job: it stops soon if it still runs */
static void cui__ed_job_drop(cui__ed_job **J) {
    if (!*J) return;
    cui__ed_atomic(&(*J)->cancel, 1);
    cui__ed_job_release(*J);
    *J = NULL;
}

static bool cui__ed_job_done(cui__ed_job *J) { return cui__ed_atomic(&J->done, 0) != 0; }
static bool cui__ed_job_stopped(cui__ed_job *J) { return cui__ed_atomic(&J->cancel, 0) != 0; }

/* piece i of the job's text: its bytes, the text's [*a, *b) */
static const char *cui__ed_job_piece(const cui__ed_job *J, int i, int *a, int *b) {
    if (J->snap) return cui__snap_piece(J->snap, i, a, b);
    *a = J->ta; *b = J->tb;
    return i == 0 ? J->copy : NULL;
}
static int cui__ed_job_pieces(const cui__ed_job *J) { return J->snap ? cui__snap_pieces(J->snap) : 1; }

/* bytes [a, b) of the job's text to out */
static void cui__ed_job_read(const cui__ed_job *J, int a, int b, char *out) {
    int lo = 0, hi = cui__ed_job_pieces(J) - 1, pa, pb;
    while (lo < hi) { int m = (lo + hi + 1) / 2; cui__ed_job_piece(J, m, &pa, &pb); if (pa <= a) lo = m; else hi = m - 1; }
    for (int i = lo; a < b; i++) {
        const char *p = cui__ed_job_piece(J, i, &pa, &pb);
        if (!p) break;
        int e = CUI_MIN(b, pb);
        if (e > a) { memcpy(out, p + (a - pa), (size_t)(e - a)); out += e - a; a = e; }
    }
}

/* Walks the lines of the job's text from ta on, as cui__ed_lw does the editor's: a line in one
 * piece is read where it lies, one across pieces is copied to scratch. */
typedef struct { const cui__ed_job *J; int pi, pa, pb, pos; const char *pp; char *scr; int scap; } cui__ed_jw;

static void cui__ed_jw_init(cui__ed_jw *w, const cui__ed_job *J) {
    memset(w, 0, sizeof *w);
    w->J = J; w->pos = J->ta;
    w->pp = cui__ed_job_piece(J, 0, &w->pa, &w->pb);
}

/* the next line: q[*ls, *le) (le: its line break or the end of the stretch); NULL past the end */
static const char *cui__ed_jw_next(cui__ed_jw *w, int *ls, int *le) {
    const cui__ed_job *J = w->J;
    static const char none[1];
    int a = w->pos, np = cui__ed_job_pieces(J), n = 0;
    if (a > J->tb) return NULL;
    *ls = a;
    for (bool first = true;; first = false) {
        while (a >= w->pb && w->pi + 1 < np) w->pp = cui__ed_job_piece(J, ++w->pi, &w->pa, &w->pb);
        if (a >= J->tb || !w->pp || a >= w->pb) break;
        const char *q = w->pp - w->pa, *p = cui__find_byte(q + a, (size_t)(w->pb - a), '\n');
        int e = p ? (int)(p - q) : w->pb;
        if (first && (p || w->pb >= J->tb)) { *le = e; w->pos = e + 1; return q; }   /* in one piece */
        if (n + (e - a) > w->scap) {
            w->scap = (n + (e - a)) * 2 + 1024;
            char *ns = realloc(w->scr, (size_t)w->scap);
            if (!ns) return NULL;
            w->scr = ns;
        }
        memcpy(w->scr + n, q + a, (size_t)(e - a));
        n += e - a; a = e;
        if (p) break;
    }
    *le = *ls + n; w->pos = *le + 1;
    return n ? w->scr - *ls : none - *ls;
}

/* the line states, from line v on; stops where they meet the kept ones */
static void cui__ed_job_states(cui__ed_job *J) {
    cui__ed_jw w;
    cui__ed_jw_init(&w, J);
    int state = J->state0, ls, le;
    for (int i = 0; i < J->n; i++) {
        if ((i & 1023) == 0 && cui__ed_job_stopped(J)) break;
        const char *s = cui__ed_jw_next(&w, &ls, &le);
        if (!s) break;
        state = cui__ed_state_step(&J->L, s, ls, le, state);
        J->out[i] = state;
        J->got = i + 1;
        int j = J->v + i + 1;
        if (j >= J->klo && j < J->khi && J->kept[j - J->klo] == state) { J->conv = true; break; }
    }
    free(w.scr);
}

/* room for more bytes in r */
static bool cui__ed_rj_room(cui__ed_job *J, int more) {
    if (J->rn + more <= J->rcap) return true;
    int c = CUI_MAX(J->rcap + J->rcap / 2, J->rn + more + 65536);
    char *p = realloc(J->r, (size_t)c);
    if (!p) return false;
    J->r = p; J->rcap = c;
    return true;
}
/* one more part: bytes [at, at + len) of the text, or (at < 0) the last len bytes put in r */
static bool cui__ed_rj_part(cui__ed_job *J, int at, int len) {
    J->newlen += len;
    if (at < 0) at = -(J->rn - len) - 1;
    cui__tpart *l = J->np ? &J->parts[J->np - 1] : NULL;
    if (l && at < 0 && l->at < 0 && -l->at - 1 + l->len == -at - 1) { l->len += len; return true; }   /* r runs on */
    if (J->np == J->pcap) {
        int c = J->pcap ? J->pcap * 2 : 1024;
        cui__tpart *p = realloc(J->parts, sizeof *p * (size_t)c);
        if (!p) return false;
        J->parts = p; J->pcap = c;
    }
    J->parts[J->np++] = (cui__tpart){ at, len };
    return true;
}

/* Replace all, as cui__ed_rall does it, as parts: the text between matches stays where it is when
 * it is long (a part that points at it); the replacements and short stretches between them go to r. */
static void cui__ed_job_rall(cui__ed_job *J) {
    cui__ed_q Q = { J->q, J->qn, J->cs, J->word, J->rx };
    cui__ed_jw w;
    cui__ed_jw_init(&w, J);
    int cur = -1, ls, le, lines = 0;
    bool ok = true;
    for (const char *s; ok && (s = cui__ed_jw_next(&w, &ls, &le)) != NULL;) {
        if ((++lines & 255) == 0) {
            if (cui__ed_job_stopped(J)) { J->err = 2; ok = false; break; }
            cui__ed_atomic(&J->progress, ls - J->progress);   /* only this thread writes it */
        }
        for (int p = ls, a, b; ok; p = b) {
            cui_regex_match m;
            int r = cui__ed_q_line(&Q, s, ls, le, p, &a, &b, &m);
            if (r < 0) { J->err = 1; ok = false; break; }
            if (r == 0) break;
            if (cur < 0) J->first = cur = a;
            int gap = a - cur, x = cui__ed_expand(&Q, J->with, s, &m, NULL);
            if (gap >= CUI__ED_PART_MIN) ok = cui__ed_rj_part(J, cur, gap) && cui__ed_rj_room(J, x);
            else {
                ok = cui__ed_rj_room(J, gap + x);
                if (ok && gap > 0) {
                    if (cur >= ls) memcpy(J->r + J->rn, s + cur, (size_t)gap);
                    else cui__ed_job_read(J, cur, a, J->r + J->rn);
                    J->rn += gap;
                    ok = cui__ed_rj_part(J, -1, gap);
                }
            }
            if (!ok) break;
            J->rn += cui__ed_expand(&Q, J->with, s, &m, J->r + J->rn);
            ok = cui__ed_rj_part(J, -1, x);
            cur = b; J->last = b; J->count++;
        }
    }
    free(w.scr);
    if (!ok) { if (!J->err) J->err = 3; return; }
    if (J->rn > 0) {   /* r's line breaks, found here rather than on the UI thread */
        if (J->rcap > J->rn) { char *p = realloc(J->r, (size_t)J->rn); if (p) { J->r = p; J->rcap = J->rn; } }
        J->rnn = (int)cui__count_byte(J->r, (size_t)J->rn, '\n');
        J->rnl = malloc(sizeof(int) * (size_t)CUI_MAX(1, J->rnn));
        if (!J->rnl) { J->err = 3; return; }
        int k = cui__fill_nl(J->r, 0, J->rn, J->rnl);
        for (int i = 0; i < k; i++) J->rnl[i]--;   /* the line break itself, not the byte after it */
    }
}

/* The match count: each block given, line by line over the snapshot, cut into blocks of about CUI__ED_FC_BLOCK at line
 * starts as cui__ed_fc_run cuts them, so the editor can put them in as they are. */
static void cui__ed_job_count(cui__ed_job *J) {
    cui__ed_q Q = { J->q, J->qn, J->cs, J->word, J->rx };
    int done = 0;
    for (int k = 0; k < J->ncr && !J->err; k++) {
        int bs = J->cr[2 * k], be = J->cr[2 * k + 1], start = bs, cnt = 0, ls, le, lines = 0;
        J->ta = bs; J->tb = be;
        cui__ed_jw w;
        cui__ed_jw_init(&w, J);
        while (w.pos < be) {
            const char *t = cui__ed_jw_next(&w, &ls, &le);
            if (!t) { J->err = 3; break; }
            for (int p = ls, a, b; cui__ed_q_line(&Q, t, ls, le, p, &a, &b, NULL) > 0; p = b) cnt++;
            if ((++lines & 255) == 0) {
                if (cui__ed_job_stopped(J)) { J->err = 2; break; }
                cui__ed_atomic(&J->progress, done + (w.pos - bs) - J->progress);   /* only this thread writes it */
            }
            if ((w.pos - start >= CUI__ED_FC_BLOCK && w.pos < be) || w.pos >= be) {   /* a block ends here */
                if (J->nres == J->rescap) {
                    int c = J->rescap ? J->rescap * 2 : 256;
                    cui__ed_fb3 *nr = realloc(J->res, sizeof *nr * (size_t)c);
                    if (!nr) { J->err = 3; break; }
                    J->res = nr; J->rescap = c;
                }
                J->res[J->nres++] = (cui__ed_fb3){ start, CUI_MIN(w.pos, be), cnt };
                start = w.pos; cnt = 0;
            }
        }
        free(w.scr);
        done += be - bs;
    }
}

/* One pass of the search over the lines from ta to the one that reaches `stop`: the first match at or after `from`, or
 * (last) the last one that starts before `limit`. 1 and [fa, fb) when there is one. */
static int cui__ed_jfind(cui__ed_job *J, const cui__ed_q *Q, int ta, int stop, int from, int limit, bool last) {
    J->ta = ta; J->tb = J->tlen;
    cui__ed_jw w;
    cui__ed_jw_init(&w, J);
    int ls, le, r = 0, lines = 0;
    for (const char *s; !J->err && (s = cui__ed_jw_next(&w, &ls, &le)) != NULL;) {
        if ((++lines & 255) == 0 && cui__ed_job_stopped(J)) { J->err = 2; break; }
        int x, y, k = last ? cui__ed_q_last(Q, s, ls, le, limit, &x, &y) : cui__ed_q_line(Q, s, ls, le, from, &x, &y, NULL);
        if (k < 0) J->err = 1;
        else if (k > 0) { J->fa = x; J->fb = y; r = 1; if (!last) break; }
        if (le >= stop) break;
    }
    free(w.scr);
    return r;
}

/* The find bar's search, as cui__ed_find does it on the editor's text: forward from `from` to the end, then from the top
 * to from's line; backward the last match before `from`, else the last one from from's line to the end. */
static void cui__ed_job_find(cui__ed_job *J) {
    cui__ed_q Q = { J->q, J->qn, J->cs, J->word, J->rx };
    if (J->dir > 0) {
        J->found = cui__ed_jfind(J, &Q, J->fl, J->tlen, J->from, 0, false);
        if (!J->found && !J->err) J->found = cui__ed_jfind(J, &Q, 0, J->fle, 0, 0, false);
    } else {
        J->found = cui__ed_jfind(J, &Q, 0, J->fle, 0, J->from, true);
        if (!J->found && !J->err) J->found = cui__ed_jfind(J, &Q, J->fl, J->tlen, 0, J->tlen + 1, true);
    }
}

static void cui__ed_job_work(cui__ed_job *J) {
    if (J->kind == 1) cui__ed_job_states(J);
    else if (J->kind == 3) cui__ed_job_count(J);
    else if (J->kind == 4) cui__ed_job_find(J);
    else cui__ed_job_rall(J);
    cui__ed_atomic(&J->done, 1);
    cui__ed_job_release(J);
}

#if defined(_WIN32)
static void __cdecl cui__ed_thread_main(void *arg) { cui__ed_job_work(arg); }
static bool cui__ed_thread(cui__ed_job *J) { return _beginthread(cui__ed_thread_main, 0, J) != (uintptr_t)-1; }
#elif defined(CUI__ED_PTHREADS)
static void *cui__ed_thread_main(void *arg) { cui__ed_job_work(arg); return NULL; }
static bool cui__ed_thread(cui__ed_job *J) {
    pthread_attr_t at;
    pthread_t t;
    if (pthread_attr_init(&at) != 0) return false;
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    bool ok = pthread_create(&t, &at, cui__ed_thread_main, J) == 0;
    pthread_attr_destroy(&at);
    return ok;
}
#else
static bool cui__ed_thread(cui__ed_job *J) { (void)J; return false; }
#endif

/* starts the job on a thread, or runs it here when none can be had */
static void cui__ed_job_go(cui__ed_job *J) {
    J->refs = 2;   /* the editor's and the work's */
    if (!cui__ed_thread(J)) cui__ed_job_work(J);
}

/* ---- the line states ---- */

/* The states of lines [v, upto) go to a job, which reads a snapshot of them (a document) or a copy
 * (a buffer: at most cui__ed_copy_bytes bytes, and the next job goes on from there). False when it
 * could not be made (no memory): the states are then found here. */
static CUI__COLD bool cui__ed_sjob_start(cui__ed *E, const cui__lang *L, int v, int upto) {
    cui_ctx *ui = E->ui;
    cui__ed_state *st = E->st;
    cui__ed_mc *mc = st->mc;
    int ta = cui__ed_ls(E, v), n = upto - v;
    if (!E->doc) n = CUI_MAX(1, CUI_MIN(n, cui__ed_line_of(E, ta + cui__ed_copy_bytes) - v));
    int tb = cui__ed_ls(E, v + n) - 1;
    cui__ed_job *J = calloc(1, sizeof *J);
    if (!J) return false;
    J->kind = 1; J->L = *L; J->v = v; J->n = n; J->epoch = mc->epoch;
    J->state0 = cui__sq_get(ui, &mc->st, v);
    J->ta = ta; J->tb = tb;
    J->out = malloc(sizeof(int) * (size_t)n);
    int klo = CUI_MAX(mc->kept0, v + 1), khi = CUI_MIN(mc->kept1, v + n + 1);
    if (khi > klo && (J->kept = malloc(sizeof(int) * (size_t)(khi - klo))) != NULL) {
        cui__sq_read(ui, &mc->st, klo, khi - klo, J->kept);
        J->klo = klo; J->khi = khi;
    }
    if (E->doc) J->snap = cui__doc_snapshot_range(E->doc, ta, tb);
    else if ((J->copy = malloc((size_t)(tb - ta) + 1)) != NULL) memcpy(J->copy, E->buf + ta, (size_t)(tb - ta));
    if (!J->out || !(J->snap || J->copy)) { J->refs = 1; cui__ed_job_release(J); return false; }
    mc->dirty = INT_MAX;
    st->sjob = J;
    cui__ed_job_go(J);
    return true;
}

/* A finished job's states go in, as far as the text is still the one they were found for: down to
 * the first line an edit touched since it began. A job that edits left nothing to give is dropped
 * at once. */
static void cui__ed_sjob_take(cui__ed *E) {
    cui__ed_state *st = E->st;
    cui__ed_mc *mc = st->mc;
    cui__ed_job *J = st->sjob;
    if (J->epoch != mc->epoch || mc->dirty <= J->v) { cui__ed_job_drop(&st->sjob); return; }
    if (!cui__ed_job_done(J)) return;
    int lim = J->v + J->got;
    bool conv = J->conv && mc->dirty == INT_MAX;
    lim = CUI_MIN(lim, mc->dirty);
    if (J->v <= mc->valid && lim > mc->valid) {
        cui__sq_write(E->ui, &mc->st, mc->valid + 1, lim - mc->valid, J->out + (mc->valid - J->v));
        mc->valid = lim;
        if (conv && lim == J->v + J->got) { mc->valid = mc->kept1 - 1; mc->kept0 = mc->kept1 = 0; }   /* as before the edit from here on */
    }
    cui__ed_job_drop(&st->sjob);
}

/* The line states (see cui__ed_mc) for language L, right from line 0 to line `upto`; false
 * when L has none. A few hundred kilobytes of lines are found here in a frame; the rest goes to a
 * job (above), and until it is done the lines below the last state known draw as well as they can
 * (see cui__edf_build_lines). */
static bool cui__ed_states(cui__ed *E, const cui__lang *L, int upto) {
    cui_ctx *ui = E->ui;
    cui__ed_state *st = E->st;
    if (!L->multi && !L->block_comments) return false;
    if (!st->mc) { st->mc = cui__alloc(ui, sizeof *st->mc); memset(st->mc, 0, sizeof *st->mc); }
    cui__ed_mc *mc = st->mc;
    int nl = E->nl;
    if (!mc->ok || mc->n != nl || mc->mode != L->mode || mc->lc != L->line_comment || mc->bt != L->backtick) {
        mc->ok = true; mc->n = nl; mc->mode = L->mode; mc->lc = L->line_comment; mc->bt = L->backtick;
        mc->valid = mc->kept0 = mc->kept1 = 0;
        mc->epoch++; mc->dirty = INT_MAX;
        cui__ed_job_drop(&st->sjob);
        cui__sq_fill(ui, &mc->st, nl + 1, 0);
    }
    cui__sq_set(ui, &mc->st, 0, L->markdown ? CUI__MD_START : 0);
    upto = CUI_CLAMP(upto, 0, nl);
    if (st->sjob) cui__ed_sjob_take(E);
    if (mc->valid >= upto) return true;
    if (st->sjob) { cui__wakeup_after(ui, 1.0f / 60.0f); return true; }   /* still at work: look again next frame */
    cui__ed_lw w = cui__ed_lw_at(E, cui__ed_ls(E, mc->valid));
    int state = cui__sq_get(ui, &mc->st, mc->valid), bytes = 0;
    bool longs = E->maxlen > cui__ed_long_bytes;   /* a very long line goes to the job before it is read here */
    for (int i = mc->valid; i < upto; i++) {
        int a, e;
        if (longs && bytes + (cui__ed_end(E, i) - cui__ed_ls(E, i)) > cui__ed_sync_bytes && cui__ed_sjob_start(E, L, i, upto)) {
            if (cui__ed_job_done(st->sjob)) cui__ed_sjob_take(E);   /* it ran here: no thread */
            if (st->sjob) cui__wakeup_after(ui, 1.0f / 60.0f);
            break;
        }
        const char *s = cui__ed_lw_next(&w, &a, &e);
        if (!s) break;
        state = cui__ed_state_step(L, s, a, e, state);
        if (i + 1 >= mc->kept0 && i + 1 < mc->kept1 && cui__sq_get(ui, &mc->st, i + 1) == state) {   /* as before the edit: right down to kept1 */
            mc->valid = mc->kept1 - 1;
            mc->kept0 = mc->kept1 = 0;
            i = mc->valid - 1;
            if (mc->valid < upto) { w.pos = cui__ed_ls(E, mc->valid); state = cui__sq_get(ui, &mc->st, mc->valid); }
            continue;
        }
        cui__sq_set(ui, &mc->st, i + 1, state);
        mc->valid = i + 1;
        bytes += e - a + 1;
        if (bytes > cui__ed_sync_bytes && mc->valid < upto && cui__ed_sjob_start(E, L, mc->valid, upto)) {
            if (cui__ed_job_done(st->sjob)) cui__ed_sjob_take(E);   /* it ran here: no thread */
            if (st->sjob) cui__wakeup_after(ui, 1.0f / 60.0f);
            break;
        }
    }
    cui__ed_lw_done(&w);
    return true;
}

/* ---- Replace all on another thread ----
 * On a document of at least cui__ed_rall_bytes, Replace all finds the matches on a job over a
 * snapshot and works out the new text as parts (cui__doc_edit_parts), which the editor applies as one
 * edit when the job is done, if the document has not changed since: any edit to it, or closing the
 * find bar, drops the job. Meanwhile the find bar says "Replacing". */

/* the job's result goes in: as cui__ed_replace_x would put the same text */
static void cui__ed_rjob_apply(cui__ed *E, cui__ed_job *J) {
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    e->last_edit = E->ui->time;
    e->last_kind = 3;
    bool ok = cui__doc_edit_parts(E->doc, J->first, J->last, J->parts, J->np, J->r, J->rn, J->rnl, J->rnn, e->cursor);
    J->r = NULL; J->rnl = NULL;   /* the document's now (or freed) */
    if (!ok) { E->refused = true; return; }
    cui__ed_doc_sync(E, true);
    st->doc_mine = cui_text_doc_revision(E->doc);
    e->cursor = e->anchor = e->last_cursor = J->first + J->newlen;
    E->changed = E->reveal = true;
    st->pref_col = -1;
    st->aff_pos = -1;
}

/* At the start of a frame: the job is dropped if the text changed or the bar closed, applied if done. */
static CUI__COLD void cui__ed_rjob_take(cui__ed *E, bool ro) {
    cui__ed_state *st = E->st;
    cui__ed_job *J = st->rjob;
    if (!E->doc || ro || st->mode != 1 || cui_text_doc_revision(E->doc) != J->rev || cui__doc_serial(E->doc) != J->serial) {
        cui__ed_job_drop(&st->rjob);
        return;
    }
    if (!cui__ed_job_done(J)) { cui__wakeup_after(E->ui, 1.0f / 60.0f); return; }
    if (!J->err && J->count > 0) cui__ed_rjob_apply(E, J);
    cui__ed_job_drop(&st->rjob);
}

static CUI__COLD void cui__ed_rjob_start(cui__ed *E, const cui__ed_q *Q, const char *with) {
    cui__ed_state *st = E->st;
    cui__ed_job *J = calloc(1, sizeof *J);
    if (!J) return;
    J->kind = 2;
    J->qn = CUI_MIN(Q->qn, (int)sizeof J->q - 1);
    memcpy(J->q, Q->q, (size_t)J->qn);
    J->cs = Q->cs; J->word = Q->word; J->rx = Q->rx;
    snprintf(J->with, sizeof J->with, "%s", with);
    J->rev = cui_text_doc_revision(E->doc); J->serial = cui__doc_serial(E->doc);
    J->ta = 0; J->tb = E->len;
    J->snap = cui__doc_snapshot_range(E->doc, 0, E->len);
    if (!J->snap) { free(J); return; }
    st->rjob = J;
    cui__ed_job_go(J);
    if (cui__ed_job_done(J)) cui__ed_rjob_take(E, E->ro);   /* it ran here: no thread */
    else cui__wakeup_after(E->ui, 1.0f / 60.0f);
}

/* ---- the match count on another thread ----
 * On a document with more than cui__ed_count_bytes still to count, the find bar's blocks not counted yet go to a job
 * over a snapshot; until it is done the bar shows the matches counted so far with a "+". Its counts are for the
 * document's revision it began at: edits made meanwhile do not stop it, and when it is done each block it counted is
 * moved through those edits (the document's log); a block an edit reached stays to be counted again (on this thread
 * when what is left is small). A new query, another document or closing the bar drops it. */

/* the job's blocks, moved to the text as it is now and put in where the find bar's blocks are still not counted */
static void cui__ed_cjob_apply(cui__ed *E, cui__ed_job *J) {
    cui__ed_fc *fc = &E->st->fc;
    unsigned rev = cui_text_doc_revision(E->doc);
    if (rev - J->rev > CUI__DOC_LOG || (int)(J->rev - cui__doc_base_rev(E->doc)) < 0) return;   /* too far back: counted again */
    int ok = 0;
    for (int i = 0; i < J->nres; i++) {   /* through each edit since: before it stays, after it moves, reached by it goes */
        cui__ed_fb3 r = J->res[i];
        bool keep = true;
        for (unsigned v = J->rev + 1; keep && v != rev + 1; v++) {
            const cui__tsplice *sp = cui__doc_splice_at(E->doc, v);
            if (sp->a >= r.e) continue;
            if (sp->b0 <= r.s - 1) { r.s += sp->b1 - sp->b0; r.e += sp->b1 - sp->b0; continue; }
            keep = false;
        }
        if (keep) J->res[ok++] = r;
    }
    if (!ok) return;
    cui__ed_fb *nb = cui__alloc(E->ui, sizeof *nb * (size_t)(fc->n + 2 * ok + 1));
    int n = 0, k = 0, prev = 0;
    for (int i = 0; i < fc->n; i++) {
        int S = prev, End = fc->b[i].end;
        prev = End;
        while (k < ok && J->res[k].e <= S) k++;
        if (fc->b[i].count >= 0) { nb[n++] = fc->b[i]; continue; }
        int p = S;
        for (; k < ok && J->res[k].s < End; k++) {
            const cui__ed_fb3 *r = &J->res[k];
            if (r->s < p || r->e > End) continue;   /* not inside this block: not whole lines of it */
            if (r->s > p) nb[n++] = (cui__ed_fb){ r->s, -1 };
            nb[n++] = (cui__ed_fb){ r->e, r->count };
            p = r->e;
        }
        if (p < End) nb[n++] = (cui__ed_fb){ End, -1 };
    }
    cui__free(E->ui, fc->b);
    fc->b = nb; fc->cap = fc->n + 2 * ok + 1; fc->n = n;
    fc->total = 0; fc->done = true;
    for (int i = 0; i < fc->n; i++) { if (fc->b[i].count >= 0) fc->total += fc->b[i].count; else fc->done = false; }
    fc->ver++;
}

/* The count's job, once a frame: a finished one goes in, a stale one goes; a new one starts when much of a big
 * document is still to count. True while a job counts (the caller then counts nothing itself). */
static bool cui__ed_cjob_step(cui__ed *E, const cui__ed_q *Q) {
    cui__ed_state *st = E->st;
    cui__ed_fc *fc = &st->fc;
    cui__ed_job *J = st->cjob;
    if (J && (!E->doc || cui__doc_serial(E->doc) != J->serial || J->cs != Q->cs || J->word != Q->word || J->rx != Q->rx ||
              J->qn != Q->qn || memcmp(J->q, Q->q, (size_t)Q->qn) != 0)) { cui__ed_job_drop(&st->cjob); J = NULL; }
    if (J) {
        if (!cui__ed_job_done(J)) return true;
        if (!J->err) cui__ed_cjob_apply(E, J);
        cui__ed_job_drop(&st->cjob);
        if (fc->done) return false;
    }
    if (!E->doc || Q->qn > 127) return false;
    long long left = 0;
    int nr = 0;
    for (int i = 0; i < fc->n; i++) if (fc->b[i].count < 0) { left += fc->b[i].end - (i ? fc->b[i - 1].end : 0); nr++; }
    if (left <= cui__ed_count_bytes) return false;   /* little: counted on this thread, a few blocks a frame */
    J = calloc(1, sizeof *J);
    if (!J) return false;
    J->kind = 3;
    J->qn = Q->qn;
    memcpy(J->q, Q->q, (size_t)Q->qn);
    J->cs = Q->cs; J->word = Q->word; J->rx = Q->rx;
    J->rev = cui_text_doc_revision(E->doc); J->serial = cui__doc_serial(E->doc);
    J->cr = malloc(sizeof(int) * 2 * (size_t)nr);
    J->snap = cui__doc_snapshot_range(E->doc, 0, E->len);
    if (!J->cr || !J->snap) { J->refs = 1; cui__ed_job_release(J); return false; }
    for (int i = 0; i < fc->n; i++)
        if (fc->b[i].count < 0) { J->cr[2 * J->ncr] = i ? fc->b[i - 1].end : 0; J->cr[2 * J->ncr + 1] = fc->b[i].end; J->ncr++; }
    st->cjob = J;
    cui__ed_job_go(J);
    if (cui__ed_job_done(J)) return cui__ed_cjob_step(E, Q);   /* it ran here: no thread */
    return true;
}

/* ---- the find bar's search on another thread ----
 * On a big document cui__ed_find_go searches only about cui__ed_find_bytes from the caret in the frame; when no match is
 * there the whole search (cui__ed_find over a snapshot) goes to a job, and the frames meanwhile cost nothing. Its match
 * is selected when it is done, if the query and the selection are still the ones it began with. An edit meanwhile starts
 * it again over the text as it is (from where the selection is now); a new query, a selection moved by the user, another
 * document or closing the bar drops it. */
static CUI__COLD void cui__ed_fjob_start(cui__ed *E, const cui__ed_q *Q, int from, int dir) {
    cui__ed_state *st = E->st;
    cui__ed_job_drop(&st->fjob);
    if (!E->doc || Q->qn <= 0 || Q->qn > 127) return;
    cui__ed_job *J = calloc(1, sizeof *J);
    if (!J) return;
    J->kind = 4;
    J->qn = Q->qn;
    memcpy(J->q, Q->q, (size_t)Q->qn);
    J->cs = Q->cs; J->word = Q->word; J->rx = Q->rx;
    J->rev = cui_text_doc_revision(E->doc); J->serial = cui__doc_serial(E->doc);
    from = CUI_CLAMP(from, 0, E->len);
    int line = cui__ed_line_of(E, from);
    J->from = from; J->dir = dir; J->fl = cui__ed_ls(E, line); J->fle = cui__ed_end(E, line); J->tlen = E->len;
    J->sa = st->ed.anchor; J->sc = st->ed.cursor;
    J->snap = cui__doc_snapshot_range(E->doc, 0, E->len);
    if (!J->snap) { J->refs = 1; cui__ed_job_release(J); return; }
    st->fjob = J;
    cui__ed_job_go(J);
    if (cui__ed_job_done(J)) cui__ed_fjob_step(E);   /* it ran here: no thread */
    else cui__wakeup_after(E->ui, 1.0f / 60.0f);
}

/* once a frame, before the keys: a finished search selects its match */
static void cui__ed_fjob_step(cui__ed *E) {
    cui__ed_state *st = E->st;
    cui__ed_job *J = st->fjob;
    if (!J) return;
    cui__ed_q Q = cui__ed_q_of(st);
    if (st->mode != 1 || !E->doc || cui__doc_serial(E->doc) != J->serial || J->cs != Q.cs || J->word != Q.word || J->rx != Q.rx ||
        J->qn != Q.qn || memcmp(J->q, Q.q, (size_t)Q.qn) != 0) { cui__ed_job_drop(&st->fjob); return; }
    if (cui_text_doc_revision(E->doc) != J->rev) {   /* the text changed under it: again, from the selection as the edits moved it */
        int skip = J->from - CUI_MIN(J->sa, J->sc), dir = J->dir;
        cui__ed_fjob_start(E, &Q, CUI_MIN(st->ed.cursor, st->ed.anchor) + skip, dir);
        return;
    }
    if (st->ed.cursor != J->sc || st->ed.anchor != J->sa) { cui__ed_job_drop(&st->fjob); return; }   /* the user went elsewhere */
    if (!cui__ed_job_done(J)) { cui__wakeup_after(E->ui, 1.0f / 60.0f); return; }
    if (J->found > 0 && !J->err) {
        st->ed.anchor = J->fa; st->ed.cursor = J->fb;
        E->reveal = E->center = true;
        st->pref_col = -1;
    }
    cui__ed_job_drop(&st->fjob);
}

/* An edit replaced lines [la, lb] with lines [la, la + k]: the states below them are kept,
 * to be confirmed (see cui__ed_mc). */
static void cui__ed_mc_splice(cui_ctx *ui, cui__ed_mc *mc, int la, int lb, int k) {
    int d = k - (lb - la);
    cui__sq_splice(ui, &mc->st, la + 1, lb - la, k, 0);   /* the state after line lb is now the one after la + k */
    /* below the edit the states that were right are kept; or else those kept before, as far as
     * they reach past the edit (kept ones from two different texts never mix) */
    int k0 = 0, k1 = 0;
    if (mc->valid > lb) { k0 = lb + 1; k1 = mc->valid + 1; }
    else if (mc->kept1 > lb + 1) { k0 = CUI_MAX(mc->kept0, lb + 1); k1 = mc->kept1; }
    mc->kept0 = k1 > k0 ? k0 + d : 0;
    mc->kept1 = k1 > k0 ? k1 + d : 0;
    mc->valid = CUI_MIN(mc->valid, la);
    mc->dirty = CUI_MIN(mc->dirty, la);   /* a job's states down to line la still hold */
    mc->n += d;
}

/* ---- painting ---- */

typedef struct {
    cui_id sid;
    int first, count, nl;
    const int *ls;              /* starts of the lines in view and the one after */
    const char *const *lt;      /* line k's bytes copied: lt[k][i] is byte i for i in [wa[k], wb[k]), all of the line, or of a */
    const int *wa, *wb, *wc;    /* very long one (see "very long lines") the stretch around the columns in view, wc[k] the */
    const bool *win;            /* column at wa[k]; win[k]: line k is such a stretch */
    int cb;                     /* the column x0 is kept at: x of column c is x0 + (c - cb) * cw, exact far out on a long line */
    bool in_block, json, empty, focused, show_line, ro;
    const int *mst;             /* languages with states: the state before each line in view (-1: not known yet, drawn plain) */
    cui__lang lang;
    int tab, cursor, anchor, caret_line, caret_col;
    int br_line[2], br_col[2];
    cui__ed_q fq;               /* the find bar's query, when it is open */
    const cui_text_mark *marks; int nmarks;   /* the app's marks that reach the lines in view */
    cui_color mark_colors[7];
    cui_color tone_tint[9], tone_line[9];   /* marks with a tone: the box, and the full color of a line */
    const cui_line_mark *gm; int gm_n; cui_color gm_col[3];   /* the gutter change marks, and their colors: added, modified, deleted */
    bool lane;                  /* the glyph lane */
    const cui_gutter_glyph *gg; int gg_n;   /* its glyphs */
    int exec_line, lane_hover;  /* 0 based, -1 none: the paused line, and the line the pointer is over in the lane */
    cui_color gl_red, gl_grey, gl_exec, exec_tint, gl_bg;   /* gl_bg: the editor's surface (a ring's hole) */
    const char *placeholder;
    float size, lh, cw, gutter, view_h;
    double sy, max_sy;
    double sx, max_sx;
    float bar_t;
    int bar_big;                /* 1 vertical thumb held or hovered, 2 horizontal */
    double caret_phase;
    const struct cui__edm_pv *mx;   /* the other cursors' selections and carets in view (NULL: none) */
    cui_color colors[CUI__TK_COUNT];
    cui_color num, num_on, band, sel, match, match_edge, brk, brk_edge, caret, muted, line, bar;
    int vc0, vc1;               /* columns in view */
    bool wrap;                  /* rows instead of lines: lr[k] is line first + k cut into rows, starting at row lrow[k] */
    const cui__ed_lr *lr;
    const int *lrow;
    int caret_row, br_row[2];
    /* the ghost text (cui_code_editor_opts.ghost; g_len 0: none): g_n rows of it below row g_row (a line, or wrapped a
     * row), which push the rows below down; on row g_row the text from byte `cursor` on moves right by g_cols columns */
    const char *g_text; int g_len, g_n, g_row, g_cols;
    const char *eol; int eol_n, eol_line;   /* cui_code_editor_opts.eol_hint (eol_n 0: none) and its line, from 0 */
    int row0;                   /* unwrapped: the row on screen of the first line in view (line k in view is row row0 + k) */
    const int *ln;              /* with folded lines in view: line k in view is ln[k] (NULL: first + k) */
    const int *le;              /* where line k in view ends */
    const cui__fold_paint *fp;  /* the fold markers (cui_code_editor_opts.folding), or NULL */
    float fold_w;               /* the fold lane's width in the gutter (0: folding off), whatever the pointer does */
} cui__ed_paint;

/* Draws s[a, b) from column col; tabs expand; only the columns in view. */
/* a plain token that is only spaces and tabs draws nothing (one that starts with a space may still hold words) */
static bool cui__ed_blank(const char *s, int a, int b) {
    for (int i = a; i < b; i++) if (s[i] != ' ' && s[i] != '	') return false;
    return true;
}

static void cui__ed_run(cui_ctx *ui, const cui__ed_paint *p, const char *s, int a, int b, int col, float x0, float y, cui_color c) {
    int i = a;
    while (i < b && col < p->vc1) {
        if (s[i] == '\t') { col = (col / p->tab + 1) * p->tab; i++; continue; }
        int j = i, cj = col;
        while (j < b && s[j] != '\t') { if (((unsigned char)s[j] & 0xC0) != 0x80) cj++; j++; }
        if (cj > p->vc0) {
            int i2 = i, c2 = col;
            while (c2 < p->vc0 && i2 < j) { i2 = cui__utf8_next(s, j, i2); c2++; }
            int j2 = i2, c3 = c2;
            while (j2 < j && c3 < p->vc1) { j2 = cui__utf8_next(s, j, j2); c3++; }
            float tx = x0 + (float)(c2 - p->cb) * p->cw;
            /* letters from a system font (Georgian, Cyrillic, CJK... with cui_font_use_system_fallback) keep to their columns */
            if (j2 > i2 && !cui__draw_text_cells_sys(ui, CUI_FONT_MONO, p->size, tx, y, p->cw, c, s + i2, j2 - i2))
                cui__draw_text_line(ui, CUI_FONT_MONO, p->size, tx, y, c, s + i2, j2 - i2, true);
        }
        col = cj;
        i = j;
    }
}

/* The row on screen of the top of line first + k: the ghost text's rows push the rows below its own down. */
static double cui__ed_prow(const cui__ed_paint *p, int k) {
    double row = p->wrap ? (double)p->lrow[k] : (double)(p->row0 + k);
    return p->g_n && row > p->g_row ? row + p->g_n : row;
}
/* line k in view; the first k in view whose line is at or after `line` (count: none); the k of a line (-1: not in view,
 * or folded away) */
static int cui__ed_pln(const cui__ed_paint *p, int k) { return p->ln ? p->ln[k] : p->first + k; }
static int cui__ed_pk_ge(const cui__ed_paint *p, int line) {
    if (!p->ln) return CUI_CLAMP(line - p->first, 0, p->count);
    int lo = 0, hi = p->count;
    while (lo < hi) { int m = (lo + hi) / 2; if (p->ln[m] < line) lo = m + 1; else hi = m; }
    return lo;
}
static int cui__ed_pk(const cui__ed_paint *p, int line) {
    int k = cui__ed_pk_ge(p, line);
    return k < p->count && cui__ed_pln(p, k) == line ? k : -1;
}
/* the row on screen of row `row` of the text (wrapped) */
static double cui__ed_vr(const cui__ed_paint *p, int row) { return (double)row + (p->g_n && row > p->g_row ? p->g_n : 0); }
/* the rows line first + k takes on screen (wrapped, the ghost's rows may sit between its own) */
static double cui__ed_prows(const cui__ed_paint *p, int k) {
    int n = p->wrap ? p->lr[k].n : 1;
    if (p->g_n && p->wrap && p->g_row >= p->lrow[k] && p->g_row < p->lrow[k] + n - 1) n += p->g_n;
    return n;
}
/* on the ghost's row (gc its columns, else 0): how far a byte's x moves right (the text from the caret on; an end at the
 * caret stays) */
static float cui__ed_gdx(const cui__ed_paint *p, int gc, int pos, bool end) {
    return gc && (end ? pos > p->cursor : pos >= p->cursor) ? (float)gc * p->cw : 0;
}
/* cui__ed_run, with the bytes from the caret on drawn gc columns further right (the ghost's first line goes between) */
static void cui__ed_run_g(cui_ctx *ui, const cui__ed_paint *p, const char *s, int a, int b, int col, float x0, float y, cui_color c, int gc) {
    if (!gc || b <= p->cursor) { cui__ed_run(ui, p, s, a, b, col, x0, y, c); return; }
    if (a < p->cursor) { cui__ed_run(ui, p, s, a, p->cursor, col, x0, y, c); col = cui__ed_adv(s, a, p->cursor, p->tab, col); a = p->cursor; }
    cui__ed_run(ui, p, s, a, b, col + gc, x0, y, c);
}

/* ---- change marks in the gutter (cui_code_editor_opts.line_marks) ---- */
static int cui__gm_end(const cui_line_mark *m) { return m->first_line + (m->kind == CUI_LINE_DELETED ? 0 : CUI_MAX(0, m->line_count)); }
/* the first range whose end is at or after `line` (ends grow with the index); n when none */
static int cui__gm_lower(const cui_line_mark *m, int n, int line) {
    int lo = 0, hi = n;
    while (lo < hi) { int k = lo + (hi - lo) / 2; if (cui__gm_end(&m[k]) < line) lo = k + 1; else hi = k; }
    return lo;
}
/* the range that covers `line`, or a deletion on its top boundary (as_top) or bottom boundary (as_bottom); -1 none */
static int cui__gm_hit(const cui_line_mark *m, int n, int line, bool top_half) {
    int deleted = -1;
    for (int k = cui__gm_lower(m, n, line); k < n && m[k].first_line <= line + 1; k++) {
        if (m[k].kind == CUI_LINE_DELETED) {
            if (m[k].first_line == (top_half ? line : line + 1) && deleted < 0) deleted = k;
        } else if (line >= m[k].first_line && line < cui__gm_end(&m[k])) return k;
    }
    return deleted;
}
/* ---- the glyph lane (cui_code_editor_opts.glyph_lane, glyphs, exec_line) ---- */
static int cui__gg_lower(const cui_gutter_glyph *g, int n, int line1) {
    int lo = 0, hi = n;
    while (lo < hi) { int k = lo + (hi - lo) / 2; if (g[k].line < line1) lo = k + 1; else hi = k; }
    return lo;
}
static void cui__ed_glyph(cui_ctx *ui, const cui__ed_paint *p, cui_vec2 c, int kind, float rad, bool ghost) {
    cui_color red = ghost ? cui_alpha(p->gl_red, 0.35f) : p->gl_red;
    switch (kind) {
    case CUI_GLYPH_BREAKPOINT_DISABLED: cui_draw_circle(ui, c, rad, p->gl_grey); break;
    case CUI_GLYPH_BREAKPOINT_UNVERIFIED:   /* a ring: set, not bound */
        cui_draw_circle(ui, c, rad, p->gl_grey);
        cui_draw_circle(ui, c, rad - CUI_MAX(1.5f, rad * 0.32f), p->gl_bg);
        break;
    case CUI_GLYPH_BREAKPOINT_LOG: {
        cui_vec2 d[4] = { { c.x, c.y - rad * 1.15f }, { c.x + rad * 1.15f, c.y }, { c.x, c.y + rad * 1.15f }, { c.x - rad * 1.15f, c.y } };
        cui_draw_polygon(ui, d, 4, red);
        break;
    }
    case CUI_GLYPH_BREAKPOINT_CONDITION: {
        cui_draw_circle(ui, c, rad, red);
        cui_color w = CUI_RGBA(0xFFFFFFE6);
        float bw = rad * 1.1f, bh = CUI_MAX(1.0f, rad * 0.22f);
        cui_draw_rect(ui, (cui_rect){ c.x - bw * 0.5f, c.y - bh * 1.6f, bw, bh }, CUI_CORNERS(0), w);
        cui_draw_rect(ui, (cui_rect){ c.x - bw * 0.5f, c.y + bh * 0.6f, bw, bh }, CUI_CORNERS(0), w);
        break;
    }
    default: cui_draw_circle(ui, c, rad, red); break;
    }
}
static void cui__ed_paint_lane(cui_ctx *ui, const cui__ed_paint *p, cui_rect r) {
    if (!p->lane || p->count <= 0) return;
    float top = r.y + CUI__ED_INSET - (float)p->sy;
    float cx = r.x + CUI__ED_LANE_X + CUI__ED_LANE * 0.5f;
    float rad = CUI_MIN(p->lh * 0.3f, 5.5f);
    int first = p->first, last = cui__ed_pln(p, p->count - 1) + 1, kh = cui__ed_pk(p, p->lane_hover), kx = cui__ed_pk(p, p->exec_line);
    int k = p->gg_n > 0 ? cui__gg_lower(p->gg, p->gg_n, first + 1) : 0;
    bool hover_has = false;
    for (; k < p->gg_n && p->gg[k].line <= last; k++) {
        int line = p->gg[k].line - 1, kk = cui__ed_pk(p, line);
        if (kk < 0) continue;
        if (line == p->lane_hover) hover_has = true;
        float y = top + (float)(cui__ed_prow(p, kk) * p->lh) + p->lh * 0.5f;
        cui__ed_glyph(ui, p, (cui_vec2){ cx, y }, p->gg[k].kind, rad, false);
    }
    if (kh >= 0 && !hover_has) {   /* where a click would put one */
        float y = top + (float)(cui__ed_prow(p, kh) * p->lh) + p->lh * 0.5f;
        cui__ed_glyph(ui, p, (cui_vec2){ cx, y }, CUI_GLYPH_BREAKPOINT, rad, true);
    }
    if (kx >= 0) {                 /* the paused line: an arrow over the dot */
        float y = top + (float)(cui__ed_prow(p, kx) * p->lh) + p->lh * 0.5f;
        float h = CUI_MIN(p->lh * 0.36f, 6.5f), x0 = cx - h * 0.9f;
        cui_vec2 a[5] = { { x0, y - h * 0.5f }, { cx + h * 0.1f, y - h * 0.5f }, { cx + h * 1.1f, y }, { cx + h * 0.1f, y + h * 0.5f }, { x0, y + h * 0.5f } };
        cui_draw_polygon(ui, a, 5, p->gl_exec);
    }
}

static void cui__ed_paint_gmarks(cui_ctx *ui, const cui__ed_paint *p, cui_rect r) {
    if (p->gm_n <= 0 || p->count <= 0) return;
    int n = p->gm_n, first = p->first, last = cui__ed_pln(p, p->count - 1) + 1;   /* lines first .. last - 1 are in view (but folded ones) */
    float top = r.y + CUI__ED_INSET - (float)p->sy;
    float bx = r.x + 2;
    for (int k = cui__gm_lower(p->gm, n, first); k < n; k++) {
        const cui_line_mark *m = &p->gm[k];
        if (m->first_line > last) break;
        if (m->first_line < 0) continue;
        if (m->kind == CUI_LINE_DELETED) {
            double row;   /* the boundary above line first_line */
            int kd = cui__ed_pk_ge(p, m->first_line);
            if (kd < p->count) row = cui__ed_prow(p, kd);
            else row = cui__ed_prow(p, p->count - 1) + cui__ed_prows(p, p->count - 1);
            float y = top + (float)(row * p->lh);
            cui_vec2 tri[3] = { { bx - 1, y - 4 }, { bx + 5, y }, { bx - 1, y + 4 } };
            cui_draw_polygon(ui, tri, 3, p->gm_col[2]);
            continue;
        }
        int ka = cui__ed_pk_ge(p, CUI_MAX(m->first_line, first)), kb = cui__ed_pk_ge(p, CUI_MIN(cui__gm_end(m), last)) - 1;
        if (ka > kb) continue;
        double r0 = cui__ed_prow(p, ka), r1 = cui__ed_prow(p, kb) + cui__ed_prows(p, kb);
        cui_draw_rect(ui, (cui_rect){ bx, top + (float)(r0 * p->lh), 3, (float)((r1 - r0) * p->lh) }, CUI_CORNERS(0), p->gm_col[m->kind == CUI_LINE_ADDED ? 0 : 1]);
    }
}

/* One mark's part in a row: a tinted box, or a wavy or straight line under the text; x and w are
 * where it goes in the view, y the row's top. */
static void cui__ed_draw_mark(cui_ctx *ui, const cui__ed_paint *p, const cui_text_mark *mk, float x, float w, float y) {
    int tone = CUI_CLAMP(mk->tone, 0, 8);
    if (mk->style != CUI_MARK_WAVY && mk->style != CUI_MARK_UNDERLINE) {
        cui_color c = tone ? p->tone_tint[tone] : p->mark_colors[CUI_CLAMP(mk->color, 0, 6)];
        cui_draw_rect(ui, (cui_rect){ x, y + 1, w, p->lh - 2 }, CUI_CORNERS(2), c);
        return;
    }
    cui_color c = tone ? p->tone_line[tone] : p->mark_colors[CUI_CLAMP(mk->color, 0, 6)];
    float yy = y + p->lh - 3.0f;
    if (mk->style == CUI_MARK_UNDERLINE) { cui_draw_line(ui, (cui_vec2){ x, yy }, (cui_vec2){ x + w, yy }, 1.2f, c); return; }
    cui_vec2 pt[48];   /* a zigzag two points wide, drawn in runs that share their end point */
    int k = 0;
    for (float px = x;; px += 2.0f) {
        bool end = px >= x + w;
        if (end) px = x + w;
        pt[k++] = (cui_vec2){ px, yy + ((((int)((px - x) * 0.5f)) & 1) ? 1.4f : -0.4f) };
        if (end || k == 48) {
            cui_draw_polyline(ui, pt, k, 1.2f, c, false);
            if (end) break;
            pt[0] = pt[k - 1]; k = 1;
        }
    }
}

/* A wrapped line's rows: selection, marks, find matches, brackets and tokens, each
 * clipped to the row's bytes. Rows are bytes [rs[j], rs[j + 1]); the last row also
 * holds the position of the newline. */
static void cui__ed_paint_wrap(cui_ctx *ui, const cui__ed_paint *p, cui_rect r, float x0, float ty, int s0, int s1) {
    cui__tok *toks = NULL;
    int tok_cap = 0;
    bool block = p->in_block;
    cui__lang plain;   /* a line whose state is not known yet */
    memset(&plain, 0, sizeof plain);
    plain.plain = true;
    for (int k = 0; k < p->count; k++) {
        const cui__ed_lr *R = &p->lr[k];
        const char *s = p->lt[k];
        int ls = p->wa[k], le = p->wb[k];   /* the line, or around its rows in view */
        int nn = le - ls;
        if (nn + 1 > tok_cap) { tok_cap = nn + 1; toks = cui__frame_alloc(ui, sizeof *toks * (size_t)tok_cap); }
        int nt;
        if (p->mst && p->mst[k] < 0) nt = cui__tokenize(&plain, false, s + ls, nn, &block, toks, tok_cap);   /* its state is not known yet */
        else if (p->lang.multi) { int ms = p->mst[k]; nt = cui__tokenize_st(&p->lang, s + ls, nn, &ms, toks, tok_cap); }
        else {
            if (p->mst) block = p->mst[k] != 0;
            nt = cui__tokenize(&p->lang, p->json, s + ls, nn, &block, toks, tok_cap);
        }
        int t0 = 0;
        for (int j = R->j0; j < R->j0 + R->nr; j++) {
            bool last = j == R->n - 1;
            int rs = R->rs[j - R->j0], re = R->rs[j - R->j0 + 1];
            int rc0 = R->lng ? (R->rc ? R->rc[j - R->j0] : 0) : j ? R->ind : 0;
            int row = p->lrow[k] + j;
            int gc = p->g_len && row == p->g_row ? p->g_cols : 0;   /* the ghost's row: the text after the caret moves right */
            float y = r.y + CUI__ED_INSET + (float)(cui__ed_vr(p, row) * p->lh - p->sy);
            if (y > r.y + r.h || y + p->lh < r.y) continue;
            if (s1 > s0 && s1 > rs && (last ? s0 <= re : s0 < re)) {
                int a = CUI_MAX(s0, rs), b = CUI_MIN(s1, re);
                float xa = (float)cui__ed_adv(s, rs, a, p->tab, rc0) * p->cw, xb = (float)cui__ed_adv(s, rs, b, p->tab, rc0) * p->cw;
                if (last && s1 > re) xb += p->cw * 0.6f;   /* the newline is selected too */
                cui_draw_rect(ui, (cui_rect){ x0 + xa, y, xb - xa, p->lh }, CUI_CORNERS(2), p->sel);
            }
            if (p->mx) cui__edm_paint_sel(ui, p->mx, s, rs, re, rs, re, rc0, last, 0, p->tab, p->cw, x0, y, p->lh, p->sel);
            for (int m = 0; m < p->nmarks; m++) {
                const cui_text_mark *mk = &p->marks[m];
                if (last ? mk->start > re : mk->start >= re) break;
                if (mk->end <= rs && !(mk->end == mk->start && mk->start == rs)) continue;
                int a = CUI_MAX(mk->start, rs), b = CUI_MIN(mk->end, re);
                float xa = (float)cui__ed_adv(s, rs, a, p->tab, rc0) * p->cw, xb = (float)cui__ed_adv(s, rs, b, p->tab, rc0) * p->cw;
                xa += cui__ed_gdx(p, gc, a, false); xb += cui__ed_gdx(p, gc, b, true);
                if (xb - xa < 2) { xa -= 1; xb = xa + 2; }
                cui__ed_draw_mark(ui, p, mk, x0 + xa, xb - xa, y);
            }
            if (p->fq.qn > 0) {   /* a match may run on into the next row: each row shows its part */
                for (int i = ls, mx, my; i <= le && cui__ed_q_line(&p->fq, s, ls, le, i, &mx, &my, NULL) > 0 && mx < re; i = my) {   /* (not x and y: y is the row's) */
                    if (my <= rs) continue;
                    int a = CUI_MAX(mx, rs), b = CUI_MIN(my, re);
                    float xa = (float)cui__ed_adv(s, rs, a, p->tab, rc0) * p->cw, xb = (float)cui__ed_adv(s, rs, b, p->tab, rc0) * p->cw;
                    xa += cui__ed_gdx(p, gc, a, false); xb += cui__ed_gdx(p, gc, b, true);
                    cui_draw_rect_border(ui, (cui_rect){ x0 + xa - 1, y + 1, xb - xa + 2, p->lh - 2 }, CUI_CORNERS(3), p->match, p->match_edge, 1);
                }
            }
            for (int m = 0; m < 2; m++)
                if (p->br_row[m] == row)
                    cui_draw_rect_border(ui, (cui_rect){ x0 + (float)p->br_col[m] * p->cw - 0.5f, y + 2, p->cw + 1, p->lh - 4 }, CUI_CORNERS(3),
                                         p->brk, p->brk_edge, 1);
            while (t0 < nt && ls + toks[t0].start + toks[t0].len <= rs) t0++;
            int pos = rs, col = rc0;
            for (int t = t0; t < nt; t++) {
                int a = ls + toks[t].start, b = a + toks[t].len;
                if (a >= re && !(last && a == re)) break;
                int a2 = CUI_MAX(a, rs), b2 = CUI_MIN(b, re);
                col = cui__ed_adv(s, pos, a2, p->tab, col);
                int ca = col;
                col = cui__ed_adv(s, a2, b2, p->tab, col);
                pos = b2;
                if (toks[t].kind == 0 && cui__ed_blank(s, a, b)) continue;   /* white space */
                cui__ed_run_g(ui, p, s, a2, b2, ca, x0, y + ty, p->colors[toks[t].kind], gc);
            }
        }
    }
}

void cui_editor_keys_default(cui_editor_keys *k) {
    memset(k, 0, sizeof *k);
    int p = CUI_MOD_PRIMARY;
    k->combo[CUI_EDK_UNDO][0] = (cui_key_combo){ p, CUI_KEY_Z };
    k->combo[CUI_EDK_REDO][0] = (cui_key_combo){ p, CUI_KEY_Y };
    k->combo[CUI_EDK_REDO][1] = (cui_key_combo){ p | CUI_MOD_SHIFT, CUI_KEY_Z };
    k->combo[CUI_EDK_CUT][0] = (cui_key_combo){ p, CUI_KEY_X };
    k->combo[CUI_EDK_COPY][0] = (cui_key_combo){ p, CUI_KEY_C };
    k->combo[CUI_EDK_PASTE][0] = (cui_key_combo){ p, CUI_KEY_V };
    k->combo[CUI_EDK_SELECT_ALL][0] = (cui_key_combo){ p, CUI_KEY_A };
    k->combo[CUI_EDK_FIND][0] = (cui_key_combo){ p, CUI_KEY_F };
    k->combo[CUI_EDK_REPLACE][0] = (cui_key_combo){ p, CUI_KEY_H };
    k->combo[CUI_EDK_GOTO_LINE][0] = (cui_key_combo){ p, CUI_KEY_G };
    cui__edm_keys_default(k);
}

/* one of the editor's own commands this frame: the usual test, or with .keys its two combinations (the keys they
 * press are taken, so nothing below sees them again) */
static bool cui__edk(cui_ctx *ui, const cui_code_editor_opts *o, int cmd, bool usual) {
    if (ui->em.edk == cmd + 1) return true;   /* the edit menu's command (cui_edit_command), during this editor's keys */
    if (!o || !o->keys) return usual;
    for (int j = 0; j < 2; j++) {
        cui_key_combo c = o->keys->combo[cmd][j];
        if (c.key && cui_shortcut(ui, c.mods, c.key)) return true;
    }
    return false;
}

/* cui_code_editor_opts.eol_hint: three columns after its line's last character (wrapped: its last row), when that is in view
 * and all of the line is here (a very long line read in part has its end out of view anyway) */
static void cui__ed_paint_eol(cui_ctx *ui, const cui__ed_paint *p, cui_rect r, float x0, float ty) {
    int k = cui__ed_pk(p, p->eol_line);
    if (k < 0) return;
    const char *s = p->lt[k];
    float x, y;
    if (p->wrap) {
        const cui__ed_lr *R = &p->lr[k];
        int j = R->n - 1;
        if (j < R->j0 || j >= R->j0 + R->nr) return;   /* its last row is out of view */
        int rs = R->rs[j - R->j0], re = R->rs[j - R->j0 + 1];
        int rc0 = R->lng ? (R->rc ? R->rc[j - R->j0] : 0) : j ? R->ind : 0;
        x = x0 + (float)cui__ed_adv(s, rs, re, p->tab, rc0) * p->cw;
        y = r.y + CUI__ED_INSET + (float)(cui__ed_vr(p, p->lrow[k] + j) * p->lh - p->sy);
    } else {
        int ls = p->wa[k], le = p->wb[k], ale = p->le[k];
        if (le < ale) return;
        x = x0 + (float)(cui__ed_adv(s, ls, le, p->tab, p->wc[k]) - p->cb) * p->cw;
        y = r.y + CUI__ED_INSET + (float)(cui__ed_prow(p, k) * p->lh - p->sy);
    }
    if (y > r.y + r.h || y + p->lh < r.y) return;
    cui__draw_text_line(ui, CUI_FONT_MONO, p->size, x + 3 * p->cw, y + ty, cui_alpha(p->muted, 0.75f), p->eol, p->eol_n, true);
}

/* The ghost text in the faint text color: its first line after the caret, the others on rows of their own below
 * (from column 0: it is inserted as it is). Only the rows in view; tabs and columns as the text's. */
static void cui__ed_paint_ghost(cui_ctx *ui, const cui__ed_paint *p, cui_rect r, float x0, float ty) {
    const char *g = p->g_text;
    int n = p->g_len;
    for (int a = 0, j = 0;; j++) {
        const char *nl = memchr(g + a, '\n', (size_t)(n - a));
        int b = nl ? (int)(nl - g) : n, e = b > a && g[b - 1] == '\r' ? b - 1 : b;
        float y = r.y + CUI__ED_INSET + (float)((double)(p->g_row + j) * p->lh - p->sy);
        if (y > r.y + r.h) break;
        if (y + p->lh >= r.y && e > a) cui__ed_run(ui, p, g, a, e, j ? 0 : p->caret_col, x0, y + ty, p->muted);
        if (!nl) break;
        a = b + 1;
    }
}

static void cui__ed_thumb(float track, double view, double max, double pos, float *at, float *len) {
    double total = view + max;
    *len = CUI_MAX(28.0f, track * (float)(view / total));
    *at = max > 0 ? (float)(pos / max) * (track - *len) : 0;
}

static void cui__paint_editor(cui_ctx *ui, cui_node *n, void *data) {
    cui__ed_paint *p = data;
    cui_rect r = n->rect;
    {   /* the wheel comes here while the pointer is over the editor and it can scroll */
        cui_rect clip = ui->dl.clip_stack[ui->dl.clip_depth - 1];
        float s = ui->scale;
        cui_rect cp = { clip.x / s, clip.y / s, clip.w / s, clip.h / s };
        cui_scroll_state *ss = cui_state(ui, p->sid, sizeof *ss);
        ss->view_w = r.w; ss->view_h = r.h;
        ss->content_w = r.w + (float)p->max_sx;
        ss->content_h = p->max_sy > 0 ? r.h + 1e6f : r.h;
        cui__paint_add_hit(ui, p->sid, cui__rect_intersect(r, cp), CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y);
    }
    if (r.h > p->view_h + 0.5f) cui_request_redraw(ui);   /* laid out taller than last frame: more lines next frame */
    bool unshaped = ui->text_unshaped;
    ui->text_unshaped = true;
    float fh = cui__font_line_height(ui, CUI_FONT_MONO, p->size);
    float ty = (p->lh - fh) * 0.5f;
    float gx = r.x + p->gutter;                     /* left edge of the code */
    float x0 = gx + CUI__ED_GAP - (float)(p->sx - (double)p->cb * p->cw);   /* column cb */
    cui_rect code = { gx, r.y, CUI_MAX(0, r.w - p->gutter), r.h };
    int s0 = CUI_MIN(p->cursor, p->anchor), s1 = CUI_MAX(p->cursor, p->anchor);
    cui_push_clip(ui, r);
    /* the caret's line, across the gutter and the code */
    int ck = cui__ed_pk(p, p->caret_line), xk = cui__ed_pk(p, p->exec_line);   /* (-1: not in view) */
    if (p->show_line && s0 == s1 && ck >= 0) {
        int bk = ck;
        float y = r.y + CUI__ED_INSET + (float)(cui__ed_prow(p, bk) * p->lh - p->sy);
        float bh = (float)cui__ed_prows(p, bk) * p->lh;   /* every row of a wrapped line */
        cui_draw_rect(ui, (cui_rect){ r.x, y, r.w, bh }, CUI_CORNERS(0), p->band);
    }
    /* the line a paused program stands on */
    if (xk >= 0) {
        int bk = xk;
        float y = r.y + CUI__ED_INSET + (float)(cui__ed_prow(p, bk) * p->lh - p->sy);
        float bh = (float)cui__ed_prows(p, bk) * p->lh;
        cui_draw_rect(ui, (cui_rect){ r.x, y, r.w, bh }, CUI_CORNERS(0), p->exec_tint);
    }
    /* line numbers */
    if (p->gutter > CUI__ED_GAP) {
        float nx = gx - 10 - p->fold_w;   /* the numbers end here (the fold lane after them) */
        for (int k = 0; k < p->count; k++) {
            int line = cui__ed_pln(p, k);
            float y = r.y + CUI__ED_INSET + (float)(cui__ed_prow(p, k) * p->lh - p->sy);
            const char *num = cui__frame_printf(ui, "%d", line + 1);
            float w = cui__text_width(ui, CUI_FONT_MONO, p->size, num, -1, true);
            bool on = p->show_line && line == p->caret_line;
            cui__draw_text_line(ui, CUI_FONT_MONO, p->size, nx - w, y + ty, on ? p->num_on : p->num, num, -1, true);
        }
        if (p->sx > 0.5f) cui_draw_rect(ui, (cui_rect){ gx, r.y, 1, r.h }, CUI_CORNERS(0), p->line);   /* code scrolled under the gutter */
    }
    if (p->fp) cui__fold_draw(ui, p->fp, r, gx, x0, 0);
    cui__ed_paint_gmarks(ui, p, r);
    cui__ed_paint_lane(ui, p, r);
    cui_push_clip(ui, code);
    cui__tok *toks = NULL;
    int tok_cap = 0;
    bool block = p->in_block;
    cui__lang plain;   /* a line whose state is not known yet */
    memset(&plain, 0, sizeof plain);
    plain.plain = true;
    if (p->wrap) cui__ed_paint_wrap(ui, p, r, x0, ty, s0, s1);
    for (int k = 0; k < (p->wrap ? 0 : p->count); k++) {
        int line = cui__ed_pln(p, k);
        const char *s = p->lt[k];
        int als = p->ls[k], ale = p->le[k];             /* the line */
        int ls = p->wa[k], le = p->wb[k], c0 = p->wc[k];   /* what is here of it, and the column it starts at */
        float y = r.y + CUI__ED_INSET + (float)(cui__ed_prow(p, k) * p->lh - p->sy);
        int gc = p->g_len && p->row0 + k == p->g_row ? p->g_cols : 0;   /* the ghost's line: the text after the caret moves right */
        /* selection */
        if (s1 > s0 && s1 > als && s0 <= ale) {
            int a = CUI_CLAMP(s0, ls, le), b = CUI_CLAMP(s1, ls, le);
            float xa = (float)(cui__ed_adv(s, ls, a, p->tab, c0) - p->cb) * p->cw, xb = (float)(cui__ed_adv(s, ls, b, p->tab, c0) - p->cb) * p->cw;
            if (s1 > ale) xb += p->cw * 0.6f;   /* the newline is selected too */
            cui_draw_rect(ui, (cui_rect){ x0 + xa, y, xb - xa, p->lh }, CUI_CORNERS(2), p->sel);
        }
        if (p->mx) cui__edm_paint_sel(ui, p->mx, s, als, ale, ls, le, c0, true, p->cb, p->tab, p->cw, x0, y, p->lh, p->sel);
        /* the app's marks, behind the find matches */
        for (int m = 0; m < p->nmarks; m++) {
            const cui_text_mark *mk = &p->marks[m];
            if (mk->start > ale) break;
            if (mk->end <= als && !(mk->end == mk->start && mk->start == als)) continue;
            if (mk->end < ls || mk->start > le) continue;   /* outside what is here of a long line: out of view */
            int a = CUI_CLAMP(mk->start, ls, le), b = CUI_CLAMP(mk->end, ls, le);
            float xa = (float)(cui__ed_adv(s, ls, a, p->tab, c0) - p->cb) * p->cw, xb = (float)(cui__ed_adv(s, ls, b, p->tab, c0) - p->cb) * p->cw;
            xa += cui__ed_gdx(p, gc, a, false); xb += cui__ed_gdx(p, gc, b, true);
            if (xb - xa < 2) { xa -= 1; xb = xa + 2; }   /* an empty match shows as a bar */
            cui__ed_draw_mark(ui, p, mk, x0 + xa, xb - xa, y);
        }
        /* find matches */
        if (p->fq.qn > 0) {
            for (int i = ls, mx, my; i <= le && cui__ed_q_line(&p->fq, s, ls, le, i, &mx, &my, NULL) > 0; i = my) {   /* (not x and y: y is the line's) */
                float xa = (float)(cui__ed_adv(s, ls, mx, p->tab, c0) - p->cb) * p->cw, xb = (float)(cui__ed_adv(s, ls, my, p->tab, c0) - p->cb) * p->cw;
                xa += cui__ed_gdx(p, gc, mx, false); xb += cui__ed_gdx(p, gc, my, true);
                cui_draw_rect_border(ui, (cui_rect){ x0 + xa - 1, y + 1, xb - xa + 2, p->lh - 2 }, CUI_CORNERS(3), p->match, p->match_edge, 1);
            }
        }
        /* the bracket pair */
        for (int m = 0; m < 2; m++)
            if (p->br_line[m] == line)
                cui_draw_rect_border(ui, (cui_rect){ x0 + (float)(p->br_col[m] - p->cb) * p->cw - 0.5f, y + 2, p->cw + 1, p->lh - 4 }, CUI_CORNERS(3),
                                     p->brk, p->brk_edge, 1);
        /* text: tokenized up to the last column in view */
        int stop = cui__ed_at_col0(s, ls, le, (double)p->vc1 + 1, p->tab, c0);
        if (stop < le) stop = cui__utf8_next(s, le, stop);
        int nn = stop - ls;
        if (nn + 1 > tok_cap) { tok_cap = nn + 1; toks = cui__frame_alloc(ui, sizeof *toks * (size_t)tok_cap); }
        if (p->mst && !p->lang.multi && p->mst[k] >= 0) block = p->mst[k] != 0;
        bool was_block = block;
        int nt;
        if (p->mst && p->mst[k] < 0) nt = cui__tokenize(&plain, false, s + ls, nn, &block, toks, tok_cap);   /* its state is not known yet */
        else if (p->lang.multi) { int ms = p->mst[k]; nt = cui__tokenize_st(&p->lang, s + ls, nn, &ms, toks, tok_cap); }
        else nt = cui__tokenize(&p->lang, p->json, s + ls, nn, &block, toks, tok_cap);
        int pos = ls, col = c0;
        for (int t = 0; t < nt; t++) {
            int a = ls + toks[t].start, b = a + toks[t].len;
            col = cui__ed_adv(s, pos, a, p->tab, col);
            int ca = col;
            col = cui__ed_adv(s, a, b, p->tab, col);
            pos = b;
            if (ca >= p->vc1) break;
            /* A plain-text token may start with whitespace and still contain text. */
            cui__ed_run_g(ui, p, s, a, b, ca, x0, y + ty, p->colors[toks[t].kind], gc);
        }
        /* a block comment opened past the columns in view still carries on (a long line's: the line states say) */
        if (stop < le && p->lang.block_comments && !p->win[k]) block = cui__ed_scan_line(&p->lang, s, ls, le, was_block);
    }
    if (p->eol_n) cui__ed_paint_eol(ui, p, r, x0, ty);
    if (p->fp) cui__fold_draw(ui, p->fp, r, gx, x0, 1);   /* the boxes after folded lines */
    /* placeholder */
    if (p->empty && p->placeholder && !p->g_len)
        cui__draw_text_line(ui, CUI_FONT_MONO, p->size, x0, r.y + CUI__ED_INSET + (float)(-p->sy) + ty, p->muted, p->placeholder, -1, true);
    if (p->g_len) cui__ed_paint_ghost(ui, p, r, x0, ty);
    /* caret */
    if (p->focused && ck >= 0) {
        float blink = 0.5f + 0.5f * cosf((float)p->caret_phase * 2.0f * CUI_PI / 1.06f);
        float a = (blink > 0.35f || p->caret_phase < 0.5 || !cui__caret_blinks(ui, p->caret_phase)) ? 1.0f : 0.0f;
        float y = r.y + CUI__ED_INSET + (float)((double)p->caret_row * p->lh - p->sy);
        float cx = x0 + (float)(p->caret_col - p->cb) * p->cw;
        cui_draw_rect(ui, (cui_rect){ roundf(cx * ui->scale) / ui->scale - 0.75f, y + ty, 1.5f, fh }, CUI_CORNERS(0.75f), cui_alpha(p->caret, a));
    }
    if (p->mx && p->focused) cui__edm_paint_carets(ui, p->mx, x0, r.y + CUI__ED_INSET, p->sy, ty, fh, p->cb, p->cw, p->lh, p->caret, p->caret_phase);
    cui_pop_clip(ui);
    /* scrollbars */
    if (p->bar_t > 0.01f) {
        if (p->max_sy > 0) {
            float at, len, w = p->bar_big == 1 ? 8 : 6;
            cui__ed_thumb(r.h - 6, r.h, p->max_sy, p->sy, &at, &len);
            cui_draw_rect(ui, (cui_rect){ r.x + r.w - w - 3, r.y + 3 + at, w, len }, CUI_CORNERS(w * 0.5f),
                          cui_alpha(p->bar, (p->bar_big == 1 ? 0.38f : 0.26f) * p->bar_t));
        }
        if (p->max_sx > 0) {
            float at, len, h = p->bar_big == 2 ? 8 : 6, track = code.w - 6 - (p->max_sy > 0 ? CUI__ED_BAR : 0);
            cui__ed_thumb(track, code.w, p->max_sx, p->sx, &at, &len);
            cui_draw_rect(ui, (cui_rect){ gx + 3 + at, r.y + r.h - h - 3, len, h }, CUI_CORNERS(h * 0.5f),
                          cui_alpha(p->bar, (p->bar_big == 2 ? 0.38f : 0.26f) * p->bar_t));
        }
    }
    cui_pop_clip(ui);
    ui->text_unshaped = unshaped;
}

/* ---- one text, several editors ----
 * Two editors can show one buffer (a split view). Each reports its edits of a frame as one
 * splice (cui_code_editor_result.splice_*); the app hands it to the other editor with
 * cui_code_editor_splice, which patches its line index, wrap counts, line states and caret
 * for just that range on its next frame, the way its own edits do, instead of reading the
 * whole text again. Each editor keeps its own undo history: another editor's splice moves
 * the steps it does not touch, and the step it touches goes with all older ones. With `.doc`
 * none of this is needed: the editors of a document follow its log (see "documents" above). */

/* The history after another editor turned [a, b0) into [a, b1). Steps are walked from the
 * newest: one whose bytes the splice does not reach moves (a splice before it shifts it, one
 * after it shifts the splice back into the text before the step); the first one it reaches
 * cannot be undone exactly any more, so it goes with everything older. The redo steps go,
 * as after any new edit. */
static void cui__ed_hist_splice(cui_ctx *ui, cui__ed_hist *h, int a, int b0, int b1) {
    for (int i = h->pos; i < h->n; i++) { h->bytes -= (size_t)(h->r[i].del_n + h->r[i].ins_n); cui__ed_rec_free(ui, &h->r[i]); }
    h->n = h->pos;
    int fa = a, fdel = b0 - a, fins = b1 - a, cut = -1;
    for (int i = h->pos - 1; i >= 0; i--) {
        cui__ed_rec *q = &h->r[i];
        if (fa + fdel <= q->at) q->at += fins - fdel;                       /* the splice is before the step */
        else if (fa >= q->at + q->ins_n) fa += q->del_n - q->ins_n;          /* after it */
        else { cut = i; break; }                                              /* in it */
        q->caret = cui__ed_map(q->caret, fa, fa + fdel, fa + fins);
    }
    if (cut < 0) return;
    int g = h->r[cut].group, k = cut + 1;
    while (k < h->n && h->r[k].group == g) k++;
    for (int i = 0; i < k; i++) { h->bytes -= (size_t)(h->r[i].del_n + h->r[i].ins_n); cui__ed_rec_free(ui, &h->r[i]); }
    memmove(h->r, h->r + k, sizeof *h->r * (size_t)(h->n - k));
    h->n -= k; h->pos -= k;
}

/* a position moved by each splice in turn */
static int cui__ed_map_all(int p, int (*sp)[3], int n) {
    for (int i = 0; i < n; i++) p = cui__ed_map(p, sp[i][0], sp[i][1], sp[i][2]);
    return p;
}

/* At the start of a frame, before the text is synced: the splices another editor made in the
 * text, applied to what this editor keeps. The index, wrap counts and line states are patched
 * once, over the range that covers them all; the caret, the scroll and the undo steps follow
 * each splice in turn. Nothing happens when the index is made from the whole text this frame
 * anyway (a new revision); splices that do not fit the text say it has to be. */
static void cui__ed_take_splice(cui_ctx *ui, cui__ed_state *st, char *buf, size_t cap, int rev) {
    if (!st->sp_on) return;
    int sp[CUI__ED_SPLICES][3], n = st->sp_n;
    memcpy(sp, st->sp, sizeof sp);
    st->sp_on = false; st->sp_n = 0;
    cui__ed_ix *ix = &st->ix;
    int a = st->sp_a, b0 = st->sp_b0, b1 = st->sp_b1;
    if (!ix->ok || ix->rev != rev) return;
    long long nlen = (long long)ix->len + (b1 - b0);
    bool fits = a >= 0 && a <= b0 && b0 <= ix->len && b1 >= a && nlen >= 0 && (size_t)nlen < cap && buf[nlen] == 0;
    if (!fits) { ix->ok = false; return; }
    if (b0 == a && b1 == a) return;
    cui__ed E;
    memset(&E, 0, sizeof E);
    E.ui = ui; E.st = st; E.buf = buf; E.cap = cap; E.len = (int)nlen;
    E.ls = ix->ls; E.nl = ix->nl; E.maxlen = ix->maxlen;
    E.tab = 4;
    cui__ed_wc *wc = st->wc;
    if (wc && wc->ok && wc->n != ix->nl) wc->ok = false;
    if (st->mc && st->mc->ok && st->mc->n != ix->nl) st->mc->ok = false;
    if (wc && wc->ok) { E.wrap = true; E.wcols = wc->key / 32; E.tab = wc->key % 32; }   /* as last frame; a new width counts again anyway */
    /* the line at the top of the view: the scroll moves with its first byte */
    double lh = st->lh_seen, top_row = 0;
    int top = -1, top_at = 0;
    if (lh > 0) {
        int row = (int)floor(st->sy / lh);
        top = E.wrap ? cui__ed_line_of_row(&E, row) : CUI_CLAMP(cui__fold_line(st->fold, row), 0, ix->nl - 1);
        top_row = E.wrap ? cui__ed_row_of_line(&E, top) : cui__fold_row(st->fold, top);
        top_at = ix->ls[top];
    }
    cui__ed_reindex(&E, a, b0, b1 - a, NULL);
    if (top >= 0) {
        int nt = cui__ed_line_of(&E, cui__ed_map_all(top_at, sp, n));
        double nrow = E.wrap && st->wc && st->wc->ok ? cui__ed_row_of_line(&E, nt) : cui__fold_row(st->fold, nt);
        st->sy = CUI_MAX(0.0, st->sy + (nrow - top_row) * lh);
    }
    cui_edit_state *e = &st->ed;
    e->cursor = cui__ed_map_all(e->cursor, sp, n);
    e->anchor = cui__ed_map_all(e->anchor, sp, n);
    e->last_cursor = cui__ed_map_all(e->last_cursor, sp, n);
    e->last_edit = 0;   /* typing after it is a new undo step */
    st->drag_a = cui__ed_map_all(st->drag_a, sp, n);
    st->drag_b = cui__ed_map_all(st->drag_b, sp, n);
    st->aff_pos = -1;
    for (int i = 0; i < n && st->mcur; i++) cui__edm_spliced(st, sp[i][0], sp[i][1], sp[i][2], false);
    for (int i = 0; i < n; i++) cui__ed_hist_splice(ui, &st->hist, sp[i][0], sp[i][1], sp[i][2]);
    if (!rev) ix->hash = cui__ed_hash_text(buf, (size_t)nlen);
}

void cui_code_editor_splice(cui_ctx *ui, cui_id editor, int start, int removed, int inserted) {
    cui__ed_state *s = cui_state(ui, editor ^ CUI__ED_SALT, sizeof *s);
    if (start < 0 || removed < 0 || inserted < 0) { s->ix.ok = false; return; }   /* not a splice: read the whole text */
    cui__ed_span_add(&s->sp_on, &s->sp_a, &s->sp_b0, &s->sp_b1, start, removed, inserted);
    if (s->sp_n < CUI__ED_SPLICES) {
        int *q = s->sp[s->sp_n++];
        q[0] = start; q[1] = start + removed; q[2] = start + inserted;
    } else {
        bool on = true;
        int *q = s->sp[CUI__ED_SPLICES - 1];
        cui__ed_span_add(&on, &q[0], &q[1], &q[2], start, removed, inserted);
    }
    ui->animating = true;
}

/* ---- the editor ---- */

static cui__ed_state *cui__ed_get(cui_ctx *ui, const char *id_str) {
    return cui_state(ui, cui_make_id(ui, id_str) ^ CUI__ED_SALT, sizeof(cui__ed_state));
}

void cui_code_editor_goto(cui_ctx *ui, const char *id, int line, int column) {
    cui__ed_state *s = cui__ed_get(ui, id);
    s->pend_goto = true;
    s->pend_line = line; s->pend_col = column;
    ui->animating = true;
}

void cui_code_editor_select(cui_ctx *ui, const char *id, int anchor, int cursor) {
    cui__ed_state *s = cui__ed_get(ui, id);
    s->pend_sel = true;
    s->pend_a = anchor; s->pend_c = cursor;
    ui->animating = true;
}

void cui_code_editor_undo_group(cui_ctx *ui, const char *id, bool open) {
    cui__ed_state *s = cui__ed_get(ui, id);
    s->ugroup = open;
    s->ugroup_on = false;
    s->ed.last_edit = 0;   /* typing before or after the group is not part of it */
}

void cui_code_editor_edit(cui_ctx *ui, const char *id, int start, int end, const char *text, int sel_anchor, int sel_cursor) {
    cui__ed_state *s = cui__ed_get(ui, id);
    size_t n = text ? cui__ed_strlen(text) : 0;
    free(s->pend_text);   /* malloc'd: a big one becomes an undo record's or a document's own */
    free(s->pend_lb);
    s->pend_lb = NULL;
    cui_text_prepared_free(s->pend_prep);
    s->pend_prep = NULL;
    s->pend_text = malloc(n + 1);
    if (!s->pend_text) return;
    if (s->doc && n >= CUI__ED_KEEP_BYTES) s->pend_nl = cui__ed_copy_lb(s->pend_text, text, (int)n, &s->pend_cr, &s->pend_lb);
    else s->pend_nl = (int)cui__ed_copy_scan(s->pend_text, text ? text : "", n, &s->pend_cr);
    s->pend_text[n] = 0;
    s->pend_n = (int)n;
    s->pend_edit = true;
    s->pend_es = start; s->pend_ee = end;
    s->pend_sa = sel_anchor; s->pend_sc = sel_cursor;
    ui->animating = true;
}

void cui_code_editor_edit_prepared(cui_ctx *ui, const char *id, int start, int end, cui_text_prepared *prep, int sel_anchor, int sel_cursor) {
    if (!prep) return;
    cui__ed_state *s = cui__ed_get(ui, id);
    free(s->pend_text); s->pend_text = NULL;
    free(s->pend_lb); s->pend_lb = NULL;
    cui_text_prepared_free(s->pend_prep);
    s->pend_prep = prep;   /* nothing read or copied here: the frame that applies it takes it as it is */
    s->pend_n = cui_text_prepared_length(prep); s->pend_nl = 0; s->pend_cr = false;
    s->pend_edit = true;
    s->pend_es = start; s->pend_ee = end;
    s->pend_sa = sel_anchor; s->pend_sc = sel_cursor;
    ui->animating = true;
}

void cui_code_editor_fold(cui_ctx *ui, const char *id, int action, int line) {
    cui__ed_state *s = cui__ed_get(ui, id);
    s->pend_fold = action; s->pend_fold_line = line;
    ui->animating = true;
}

void cui_code_editor_find(cui_ctx *ui, const char *id, const char *query) {
    cui__ed_state *s = cui__ed_get(ui, id);
    if (!query) { s->mode = 0; return; }
    snprintf(s->query, sizeof s->query, "%s", query);
    s->mode = 1;
    s->rep_show = false;
    s->bar_focus = s->pend_find = true;
    ui->animating = true;
}

void cui_code_editor_find_ex(cui_ctx *ui, const char *id, const char *query, int flags) {
    cui__ed_state *s = cui__ed_get(ui, id);
    if (flags != CUI_FIND_KEEP) {
        s->f_case = (flags & CUI_FIND_CASE) != 0;
        s->f_word = (flags & CUI_FIND_WORD) != 0;
        s->f_rx = (flags & CUI_FIND_REGEX) != 0;
    }
    if (query) snprintf(s->query, sizeof s->query, "%s", query);
    s->mode = 1;
    s->rep_show = false;
    s->bar_focus = true;
    if (query) s->pend_find = true;
    ui->animating = true;
}

bool cui_code_editor_find_state(cui_ctx *ui, const char *id, char *query, int cap, int *flags) {
    cui__ed_state *s = cui__ed_get(ui, id);
    if (query && cap > 0) snprintf(query, (size_t)cap, "%s", s->query);
    if (flags) *flags = (s->f_case ? CUI_FIND_CASE : 0) | (s->f_word ? CUI_FIND_WORD : 0) | (s->f_rx ? CUI_FIND_REGEX : 0);
    return s->mode == 1;
}

void cui_code_editor_replace(cui_ctx *ui, const char *id, const char *query, const char *with) {
    cui__ed_state *s = cui__ed_get(ui, id);
    if (query) { snprintf(s->query, sizeof s->query, "%s", query); s->pend_find = true; }
    if (with) snprintf(s->repl, sizeof s->repl, "%s", with);
    s->mode = 1;
    s->rep_show = true;
    s->bar_focus = true;
    ui->animating = true;
}

/* how Enter indents: 3 markdown lists, 1 braces (C, C++, JavaScript, TypeScript, Rust, Go,
 * JSON), 2 colons (Python), 0 neither */
static int cui__ed_lang_kind(const char *lang) {
    if (lang && (!strcmp(lang, "markdown") || !strcmp(lang, "md"))) return 3;
    static const char *const braces[] = { "c", "cpp", "c++", "h", "js", "ts", "javascript", "typescript", "rust", "rs", "go", "json" };
    if (!lang) return 0;
    for (int i = 0; i < CUI_COUNTOF(braces); i++) if (!strcmp(lang, braces[i])) return 1;
    return !strcmp(lang, "python") || !strcmp(lang, "py") ? 2 : 0;
}

static cui_code_editor_result cui__code_editor_ex_body(cui_ctx *ui, const char *id_str, char *buf, size_t cap, const cui_code_editor_opts *o);

/* left to right in any interface: see cui__keep_ltr */
cui_code_editor_result cui_code_editor_ex(cui_ctx *ui, const char *id_str, char *buf, size_t cap, const cui_code_editor_opts *o) {
    int first = ui->node_count;
    cui_code_editor_result r = cui__code_editor_ex_body(ui, id_str, buf, cap, o);
    cui__keep_ltr(ui, first);
    return r;
}

/* One frame of the editor's view, around the editing context: ids, metrics, the box from
 * the last frame and the scroll limits. */
typedef struct {
    cui__ed *E;
    const cui_code_editor_opts *o;
    cui_code_editor_result *res;
    const char *id_str;
    cui_id id, lid, sid, fid, rid, gid; /* the editor, its lines, its scroll, the find, replace and go to fields */
    int lang_kind;
    float size, lh, cw, gutter, height; /* text size, line height, column width */
    cui_rect br; bool known;            /* the lines' box, last frame (known: it has one) */
    float code_w, gx;                   /* the code's width, and where it starts (right of the gutter) */
    double view_h, content_h, max_sy;
    double max_sx;
    bool over_vbar, over_hbar;          /* the pointer is over a scrollbar's zone */
    int mods; bool shift, prim;
    bool word_mod, line_mod;            /* the platform's word and line modifiers */
    cui_interact lr;
    bool focused;
    int caret_line, caret_col;
    int caret_row, caret_vcol;          /* the caret's row from the top of the text, and its column in that row (wrapped) */
    bool fold_moved;                    /* folds changed this frame: the rows' height is found again */
    bool gutter_hover;                  /* the pointer is over the gutter: the fold markers show */
    bool mm_hot;                        /* the minimap is hovered or held */
    int lane_hover;                     /* the line under the pointer in the glyph lane, 0 based; -1 none */
    bool g_on;                          /* the ghost text shows: g_n rows of it under row g_row (a line, or wrapped a row), */
    int g_n, g_row, g_cols, g_cn;       /* its first line g_cols columns wide; g_cn: its rows counted in content_h */
    int g_len, g_lines, g_n1, g_wide;   /* found once a frame: its bytes, its line breaks, its first line's bytes, the widest other line's columns */
} cui__edf;

/* multiple cursors (cui_editor_multi.h): the frame's start, the keys (true: they moved or edited), a press and a drag
 * (true: taken), what is in view */
static void cui__edm_frame(cui__edf *f);
static bool cui__edm_keys(cui__edf *f);
static bool cui__edm_press(cui__edf *f, int line, double col);
static bool cui__edm_drag(cui__edf *f, int line, double col, int pos);
static const struct cui__edm_pv *cui__edm_view(cui__edf *f, int a, int b);
static void cui__edm_fold_out(cui__edf *f);       /* with folding: the other carets out of lines just folded */
static bool cui__edm_fold_reveal(cui__edf *f);    /* the folds around the other carets open (true: some did) */

/* ---- ghost text (cui_code_editor_opts.ghost) ---- */

/* Whether the ghost shows now (the caret at ghost_at, no selection, the lines focused, not read only), and where. */
static void cui__edf_ghost(cui__edf *f) {
    const cui_code_editor_opts *o = f->o;
    f->g_on = false; f->g_n = 0;
    if (!o->ghost) return;
    cui__ed *E = f->E;
    cui_edit_state *e = &E->st->ed;
    if (!o->ghost[0] || E->ro || E->ui->focus != f->lid || e->cursor != e->anchor || e->cursor != o->ghost_at) return;
    if (cui__edm_count(E->st)) return;   /* not with several cursors */
    if (!f->g_len) {
        const char *g = o->ghost;
        f->g_len = (int)CUI_MIN(strlen(g), (size_t)(INT_MAX / 2));
        f->g_n1 = -1;
        for (int a = 0;;) {
            const char *nl = memchr(g + a, '\n', (size_t)(f->g_len - a));
            int b = nl ? (int)(nl - g) : f->g_len, end = b > a && g[b - 1] == '\r' ? b - 1 : b;
            if (f->g_n1 < 0) f->g_n1 = end;
            else { f->g_lines++; f->g_wide = CUI_MAX(f->g_wide, cui__ed_adv(g, a, end, E->tab, 0)); }
            if (!nl) break;
            a = b + 1;
        }
    }
    f->g_on = true;
    f->g_n = f->g_lines;
    int col;
    if (E->wrap) f->g_row = cui__ed_vrow(E, e->cursor, &col);
    else { int ln = cui__ed_line_of(E, e->cursor); f->g_row = cui__ed_lrow(E, ln); col = cui__ed_col_at(E, ln, e->cursor); }
    f->g_cols = cui__ed_adv(o->ghost, 0, f->g_n1, E->tab, col) - col;
}

/* a row on screen to the row of the text under it (a row of the ghost: the caret's); and for the rows in view, the
 * first row of the text at or below it */
static int cui__edf_g_hit(const cui__edf *f, int v) { return !f->g_n || v <= f->g_row ? v : v <= f->g_row + f->g_n ? f->g_row : v - f->g_n; }
static double cui__edf_g_real(const cui__edf *f, double v) { return v <= f->g_row ? v : v <= f->g_row + f->g_n ? f->g_row + 1 : v - f->g_n; }

/* Ctrl+Right on the ghost: past its white space, then to the end of the word (or the run of punctuation) there */
static int cui__ed_ghost_word(const char *g, int n, int i) {
    while (i < n && (g[i] == ' ' || g[i] == '\t' || g[i] == '\n' || g[i] == '\r')) i++;
    if (i >= n) return n;
    int k = cui__ed_class((unsigned char)g[i]);
    while (i < n && g[i] != '\n' && g[i] != '\r' && cui__ed_class((unsigned char)g[i]) == k) i++;
    return i;
}

/* The keys the ghost takes before anything else: Tab inserts all of it, Ctrl+Right its next word, both as one undo step
 * of their own, verbatim (no auto-indent); Esc drops it. */
static void cui__edf_ghost_keys(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    const char *g = f->o->ghost;
    int take = 0;
    st->tab_free = false;   /* the next Tab is the ghost's, not focus navigation's */
    if (cui_key_pressed(ui, CUI_KEY_TAB) && !(f->mods & (CUI_MOD_CTRL | CUI_MOD_SHIFT | CUI_MOD_ALT | CUI_MOD_SUPER))) {
        take = f->g_len;
        ui->kpressed[CUI_KEY_TAB] = 0;
    } else if (f->word_mod && !f->shift && ui->kpressed[CUI_KEY_RIGHT]) {
        for (int rep = ui->kpressed[CUI_KEY_RIGHT]; rep > 0 && take < f->g_len; rep--) take = cui__ed_ghost_word(g, f->g_len, take);
        ui->kpressed[CUI_KEY_RIGHT] = 0;
    } else if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) {
        f->res->ghost_dismissed = true;
        ui->kpressed[CUI_KEY_ESCAPE] = 0;
    }
    if (take > 0) {
        e->last_edit = 0;
        if (cui__ed_replace(E, e->cursor, e->cursor, g, take, 3)) f->res->ghost_taken = take;
        e->last_edit = 0;   /* typing after it is a step of its own */
    }
}

/* ---- folding (cui_code_editor_opts.folding; the folds themselves are cui_fold.c) ----
 * st->fold lives while folding is on. Unwrapped, rows on screen leave folded lines out through the folds' hidden runs
 * (cui__ed_rows and the functions after it); wrapped, a folded line counts no rows in the wrap counts, kept so as folds
 * close and open (cui__ed_fold_rows). The lines in view are then the lines shown, not one run (cui__ed_paint.ln). */

/* The text as cui_fold.c and cui_minimap.c read it: a line's first CUI__LINES_CAP bytes, and the line states. Lines
 * asked for in order (fold all) cost no index lookups: the next line starts after this one's line break. */
typedef struct { cui__ed *E; int ni, nls; } cui__ed_srcu;
static CUI__COLD const char *cui__ed_src_line(void *u, int i, int *ls, int *le) {
    cui__ed_srcu *s = u;
    const cui__ed *E = s->E;
    if (i < 0 || i >= E->nl) return NULL;
    int a = i == s->ni ? s->nls : cui__ed_ls(E, i), cs, ce, e;
    const char *q = a < E->len ? cui__ed_chunk(E, a, &cs, &ce) : NULL;
    const char *nl = q ? memchr(q + a, '\n', (size_t)(CUI_MIN(ce, a + CUI__LINES_CAP + 1) - a)) : NULL;
    e = nl ? (int)(nl - q) : i == E->nl - 1 ? E->len : cui__ed_end(E, i);
    s->ni = i + 1; s->nls = e + 1;
    *ls = a; *le = CUI_MIN(e, a + CUI__LINES_CAP);
    return cui__ed_span(E, *ls, *le);
}
static int cui__ed_src_state(void *u, int i) {
    const cui__ed *E = ((cui__ed_srcu *)u)->E;
    cui__ed_mc *mc = E->st->mc;
    return mc && mc->ok && i <= mc->valid && i <= mc->n ? cui__sq_get(E->ui, &mc->st, i) : -1;
}
static cui__lines cui__ed_src(cui__ed_srcu *s, cui__ed *E) {
    s->E = E; s->ni = -1; s->nls = 0;
    cui__lines L = { cui__ed_src_line, cui__ed_src_state, s, E->nl, E->tab };
    return L;
}

/* lines [la, lb] became [la, la + k]: the folds and the minimap's bars follow */
static CUI__COLD void cui__ed_x_splice(cui__ed *E, int la, int lb, int k) {
    if (E->st->fold) cui__fold_splice(E->ui, E->st->fold, la, lb, k);
    if (E->st->mm) cui__mini_splice(E->ui, E->st->mm, la, lb, k);
}

/* Wrapped: the lines folded since the folds last looked take no rows, the lines shown again a guess (counted when in
 * view, as for a new text); all: after the counts were made again, every folded line. Many lines: counted again. */
static CUI__COLD void cui__ed_fold_rows(cui__ed *E, bool all) {
    cui__fold *F = E->st->fold;
    cui__ed_wc *wc = E->st->wc;
    if (!F) return;
    int a = all ? 0 : CUI_MAX(0, F->chg0), b = all ? E->nl : CUI_MIN(E->nl, F->chg1);
    F->chg0 = F->chg1 = 0;
    if (!wc || !wc->ok || wc->n != E->nl || a >= b || (all && !F->vn)) return;   /* (made again later, with all) */
    cui__sq *q = &wc->rows;
    int off, bi = cui__sq_at(E->ui, q, a, &off), shown = 0, j = 0;   /* one pass, block by block: folded lines no rows */
    while (j < F->vn && F->vb[j] < a) j++;
    q->fixed = CUI_MIN(q->fixed, bi);
    for (int i = a; i < b && bi < q->nb; bi++, off = 0) {
        cui__sqb *bk = &q->b[bi];
        for (int k = off; k < bk->n && i < b; k++, i++) {
            while (j < F->vn && F->vb[j] < i) j++;
            if (j < F->vn && F->va[j] <= i) { bk->sum -= cui__sq_val(q, bk->v[k]); bk->v[k] = 0; }
            else shown += bk->v[k] == 0;   /* a line shown again that has no rows yet */
        }
    }
    if (all || !shown) return;
    int W = CUI_MAX(1, wc->key / 32);
    if (shown > CUI__ED_BIG_LINES && E->wrap && E->wcols > 0) { wc->ok = false; cui__ed_wrap_sync(E); return; }   /* many: all again */
    for (int i = a, gap; i < b; i = cui__fold_next(F, gap)) {   /* a line shown again that had no rows: a guess */
        gap = CUI_MIN(cui__fold_gap(F, i), b);
        for (int l = i; l < gap; l++)
            if (cui__sq_get(E->ui, q, l) == 0) { int n = cui__ed_end(E, l) - cui__ed_ls(E, l); cui__sq_set(E->ui, q, l, n > W ? -((n + W - 1) / W) : -1); }
    }
}

/* wrapped: count the lines shown among [first, last) whose rows are a guess (as cui__ed_wrap_count) */
static CUI__COLD bool cui__ed_fold_count(const cui__ed *E, int first, int last) {
    const cui__fold *F = E->st->fold;
    bool moved = false;
    for (int i = cui__fold_next(F, first); i < last; i = cui__fold_next(F, i)) {
        int gap = CUI_MIN(cui__fold_gap(F, i), last);
        if (cui__ed_wrap_count(E, i, gap)) moved = true;
        i = gap;
    }
    return moved;
}

/* the lines shown among [first, last), at most cap of them, in frame memory */
static CUI__COLD int *cui__ed_fold_shown(cui__ed *E, int first, int last, int cap, int *count) {
    const cui__fold *F = E->st->fold;
    int *ln = cui__frame_alloc(E->ui, sizeof(int) * (size_t)CUI_MAX(1, cap)), n = 0;
    for (int i = cui__fold_next(F, first); i < last && n < cap; i = cui__fold_next(F, i + 1)) ln[n++] = i;
    *count = n;
    return ln;
}

/* Folds or opens at a line (0 based): a cui_code_editor_fold request, or a press on a marker. The line at the top of
 * the view stays there; a caret folded away goes to the end of the line shown above it. */
static CUI__COLD void cui__edf_fold_act(cui__edf *f, int act, int line) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui__fold *F = st->fold;
    cui_ctx *ui = E->ui;
    cui__ed_srcu su;
    cui__lines L = cui__ed_src(&su, E);
    bool md = f->lang_kind == 3, changed = false;
    line = CUI_CLAMP(line, 0, E->nl - 1);
    int top = CUI_CLAMP(cui__ed_rline(E, (int)floor(st->sy / f->lh)), 0, E->nl - 1);
    double off = st->sy - (double)cui__ed_lrow(E, top) * f->lh;
    if (act == CUI_FOLD_TOGGLE) act = cui__fold_at(F, line) >= 0 ? CUI_FOLD_OPEN : CUI_FOLD_CLOSE;
    if (act == CUI_FOLD_OPEN) changed = cui__fold_unset(ui, F, line) || cui__fold_reveal(ui, F, line);
    else if (act == CUI_FOLD_CLOSE) { int e, h = cui__fold_around(&L, md, F, line, &e); changed = h >= 0 && cui__fold_set(ui, F, h, e); }
    else if (act == CUI_FOLD_ALL) { int n = F->n; changed = cui__fold_all(ui, F, &L, md) != n || n > 0; }
    else if (act == CUI_FOLD_OPEN_ALL) { changed = F->n > 0; cui__fold_clear(F); }
    if (!changed) return;
    f->fold_moved = true;
    cui__ed_fold_rows(E, false);
    cui_edit_state *e = &st->ed;
    int cl = cui__ed_line_of(E, e->cursor);
    if (cui__fold_hidden(F, cl)) {
        e->cursor = e->anchor = e->last_cursor = cui__ed_end(E, cui__fold_prev(F, cl));
        st->pref_col = st->aff_pos = -1;
        ui->caret_time = ui->time;
    } else if (cui__fold_hidden(F, cui__ed_line_of(E, e->anchor))) e->anchor = e->cursor;
    if (st->mcur) cui__edm_fold_out(f);   /* the other carets the same way */
    bool shown = !cui__fold_hidden(F, top);
    top = cui__fold_prev(F, top);
    st->sy = CUI_MAX(0.0, (double)cui__ed_lrow(E, top) * f->lh + (shown ? off : 0));
}

/* where a folded line's box is: the row (wrapped: the line's last) and its left and right on screen */
static CUI__COLD int cui__edf_fold_box(cui__edf *f, int line, float *x0, float *x1) {
    cui__ed *E = f->E;
    int end = cui__ed_end(E, line), col, row;
    if (E->wrap) row = cui__ed_vrow(E, end, &col);
    else { row = cui__ed_lrow(E, line); col = cui__ed_col_at(E, line, end); }
    *x0 = f->gx + CUI__ED_GAP + (float)((double)col * f->cw - E->st->sx) + f->cw * 0.6f;
    *x1 = *x0 + CUI__FOLD_BOX_COLS * f->cw;
    return row;
}

/* The pointer over a fold marker or a folded line's box: a hand, and a press there folds or opens the block (returns
 * true: the press is taken). Over the gutter the markers show. */
static CUI__COLD bool cui__edf_fold_pointer(cui__edf *f, int row) {
    cui__ed *E = f->E;
    cui_ctx *ui = E->ui;
    cui__fold *F = E->st->fold;
    if (!F || !f->lr.hovered || f->over_vbar || f->over_hbar || E->st->bar_drag || row < 0) return false;
    f->gutter_hover = ui->mx < f->gx;
    int line = cui__ed_rline(E, row);
    if (line < 0 || line >= E->nl) return false;
    bool folded = cui__fold_at(F, line) >= 0, hit = false;
    if (ui->mx >= f->gx - CUI__FOLD_W - 4 && ui->mx < f->gx) {   /* the lane */
        cui__ed_srcu su;
        cui__lines L = cui__ed_src(&su, E);
        hit = folded || cui__fold_starts(&L, f->lang_kind == 3, line);
    } else if (folded && ui->mx >= f->gx) {
        float x0, x1;
        hit = cui__edf_fold_box(f, line, &x0, &x1) == row && ui->mx >= x0 && ui->mx < x1;
    }
    if (!hit) return false;
    cui__set_cursor(ui, CUI_CURSOR_HAND);
    if (!ui->mpressed[0] || (ui->mods & (CUI_MOD_SHIFT | CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER))) return false;
    cui__edf_fold_act(f, folded ? CUI_FOLD_OPEN : CUI_FOLD_CLOSE, line);
    return true;
}

/* after the motion keys: a caret moved into folded lines goes past them (forward: to the next line shown, back or at
 * the end of the text: to the end of the folded line) */
static CUI__COLD void cui__edf_fold_skip(cui__edf *f, int before) {
    cui__ed *E = f->E;
    cui_edit_state *e = &E->st->ed;
    cui__fold *F = E->st->fold;
    int line = cui__ed_line_of(E, e->cursor);
    if (e->cursor == before || !cui__fold_hidden(F, line)) return;
    int nx = cui__fold_next(F, line);
    int to = e->cursor > before && nx < E->nl ? cui__ed_ls(E, nx) : cui__ed_end(E, cui__fold_prev(F, line));
    e->cursor = to;
    if (!f->shift) e->anchor = to;
}

/* before the view follows the caret: a caret or selection end inside folded lines (a find match, go to line, undo, a
 * selection from code) opens the folds around it, the other carets' too (.multi_cursor). Select all keeps them. */
static CUI__COLD void cui__edf_fold_reveal(cui__edf *f) {
    cui__ed *E = f->E;
    cui_edit_state *e = &E->st->ed;
    cui__fold *F = E->st->fold;
    if (!F->vn) return;
    bool a = false, b = false, o = E->st->mcur && cui__edm_fold_reveal(f);
    if (F->vn && !(e->anchor == 0 && e->cursor == E->len)) {
        int lc = cui__ed_line_of(E, e->cursor), la = e->anchor == e->cursor ? lc : cui__ed_line_of(E, e->anchor);
        a = cui__fold_reveal(E->ui, F, lc); b = la != lc && cui__fold_reveal(E->ui, F, la);
    }
    if (!a && !b && !o) return;
    f->fold_moved = true;
    cui__ed_fold_rows(E, false);
}

/* at the start of a frame: the folds and the minimap made or let go as the options say, a request applied */
static CUI__COLD void cui__edf_fold_begin(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_ctx *ui = E->ui;
    const cui_code_editor_opts *o = f->o;
    if (!o->folding && st->fold) {   /* off: every line shows again */
        cui__fold_free(ui, st->fold);
        st->fold = NULL;
        if (st->wc && st->wc->ok) { st->wc->ok = false; if (E->wrap) cui__ed_wrap_sync(E); }
    } else if (o->folding && !st->fold) {
        st->fold = cui__alloc(ui, sizeof *st->fold);
        memset(st->fold, 0, sizeof *st->fold);
    }
    if (!o->minimap && st->mm) { cui__mini_free(ui, st->mm); st->mm = NULL; }
    else if (o->minimap && !st->mm) { st->mm = cui__alloc(ui, sizeof *st->mm); memset(st->mm, 0, sizeof *st->mm); }
    if (st->mm) cui__mini_lines(ui, st->mm, E->nl);
    cui__fold *F = st->fold;
    if (!F) { st->pend_fold = 0; return; }
    if (F->vn && F->vb[F->vn - 1] >= E->nl) cui__fold_clear(F);   /* not for this text */
    cui__ed_fold_rows(E, false);
    if (st->pend_fold) {
        int act = st->pend_fold, line = st->pend_fold_line;
        st->pend_fold = 0;
        cui__edf_fold_act(f, act, line > 0 ? line - 1 : cui__ed_line_of(E, st->ed.cursor));
        E->reveal = true;
    }
}

/* what the paint draws of the folds: the markers of the lines in view (folded ones; all while over the gutter), and
 * the boxes after folded lines */
static CUI__COLD const cui__fold_paint *cui__edf_fold_paint(cui__edf *f, const cui__ed_paint *p, bool dark) {
    cui__ed *E = f->E;
    cui_ctx *ui = E->ui;
    const cui__fold *F = E->st->fold;
    if (p->count <= 0 || (!f->gutter_hover && !F->n)) return NULL;
    cui__fold_paint *fp = cui__frame_alloc(ui, sizeof *fp);
    memset(fp, 0, sizeof *fp);
    float *dy = cui__frame_alloc(ui, sizeof(float) * 2 * (size_t)p->count), *by = dy + p->count;
    uint8_t *kind = cui__frame_alloc(ui, (size_t)p->count);
    int *col = cui__frame_alloc(ui, sizeof(int) * (size_t)p->count), n = 0;
    cui__ed_srcu su;
    cui__lines L = cui__ed_src(&su, E);
    bool md = f->lang_kind == 3;
    for (int k = 0; k < p->count; k++) {
        int line = cui__ed_pln(p, k);
        int kd = cui__fold_at(F, line) >= 0 ? 2 : f->gutter_hover && cui__fold_starts(&L, md, line) ? 1 : 0;
        if (!kd) continue;
        double row = cui__ed_prow(p, k), brow = row;
        int c = 0;
        if (kd == 2) {
            if (p->wrap) brow = cui__ed_vr(p, cui__ed_vrow(E, p->le[k], &c));
            else c = cui__ed_col_at(E, line, p->le[k]);
        }
        dy[n] = (float)(CUI__ED_INSET + row * p->lh - p->sy);
        by[n] = (float)(CUI__ED_INSET + brow * p->lh - p->sy);
        kind[n] = (uint8_t)kd; col[n] = c; n++;
    }
    fp->n = n; fp->dy = dy; fp->by = by; fp->kind = kind; fp->col = col;
    fp->lh = p->lh; fp->cw = p->cw; fp->fw = CUI__FOLD_W; fp->cb = p->cb;
    fp->hover = f->gutter_hover;
    fp->mark = cui_alpha(CUI_C(ui, TEXT_MUTED), 0.8f);
    fp->mark_on = CUI_C(ui, TEXT_SECONDARY);
    fp->box = cui_alpha(CUI_C(ui, FOREGROUND), dark ? 0.08f : 0.05f);
    fp->box_edge = cui_alpha(CUI_C(ui, TEXT_MUTED), dark ? 0.45f : 0.4f);
    fp->dots = CUI_C(ui, TEXT_SECONDARY);
    return fp;
}

/* ---- the minimap (cui_code_editor_opts.minimap; its bars and paint are cui_minimap.c) ----
 * The lines and the strip sit in a row; the strip shows the rows of the text around the view, one bar a row. */

static cui_id cui__edf_mm_id(const cui__edf *f) { return f->id ^ 0x4D4D41u; }

/* A press on the strip, then a drag, scrolls the text: the box of the rows in view follows the pointer (a press outside
 * it centres the box there). Runs with the input, on the strip's box from the last frame. */
static CUI__COLD void cui__edf_mm_input(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_ctx *ui = E->ui;
    cui__minimap *M = st->mm;
    cui_id id = cui__edf_mm_id(f);
    cui_interact in = cui__interact(ui, id, CUI_IF_DRAG);
    f->mm_hot = in.hovered || M->drag;
    if (!ui->mdown[0]) M->drag = false;
    if (!cui__has_prev_rect(ui, id) || !f->known || f->max_sy <= 0) return;
    cui_rect r = cui__prev_rect(ui, id);
    cui__mini_geo g;
    cui__mini_geo_of(&g, r.h, (int)(f->content_h / f->lh), f->lh, st->sy, f->max_sy, f->view_h);
    float py = ui->my - r.y;
    if (in.hovered && ui->mpressed[0]) {
        M->drag = true;
        M->grab = py >= g.vy && py < g.vy + g.vh ? py - g.vy : g.vh * 0.5f;
    }
    if (M->drag && in.active && ui->mdown[0]) {
        st->sy = CUI_CLAMP((double)(py - M->grab) / g.k, 0.0, f->max_sy);
        st->last_activity = ui->time;
    }
}

/* the row that holds the lines and the strip */
static CUI__COLD void cui__edf_mm_open(cui__edf *f) {
    cui_ctx *ui = f->E->ui;
    int row = cui__node_new(ui, f->id ^ 0x4D4D52u);
    ui->nodes[row].dir = CUI_ROW; ui->nodes[row].w = CUI_FILL; ui->nodes[row].h = CUI_FILL;
    cui__open(ui, row);
}

/* the strip, right of the lines (and the row closed): the bars of the rows it shows */
static CUI__COLD void cui__edf_mm_build(cui__edf *f, const cui__lang *L, bool json, bool dark) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_ctx *ui = E->ui;
    cui_id id = cui__edf_mm_id(f);
    int node = cui__leaf(ui, id, CUI_PX(CUI__MINI_W), CUI_FILL);
    cui__mark_interactive(ui, node, CUI_IF_DRAG);
    float h = cui__has_prev_rect(ui, id) ? cui__prev_rect(ui, id).h : f->br.h;
    cui__mini_geo g;
    int rows = cui__ed_rows(E);
    cui__mini_geo_of(&g, h, (int)(f->content_h / f->lh), f->lh, st->sy, f->max_sy, f->view_h);
    int r0 = CUI_MAX(0, (int)floor(g.top)), cap = (int)(h / g.rh) + 2;
    cap = CUI_MAX(0, CUI_MIN(cap, rows - r0));
    float *y = cui__frame_alloc(ui, sizeof(float) * (size_t)CUI_MAX(1, cap));
    cui__mini_bar *b = cui__frame_alloc(ui, sizeof *b * (size_t)CUI_MAX(1, cap));
    cui__ed_srcu su;
    cui__lines src = cui__ed_src(&su, E);
    int line = CUI_CLAMP(cui__ed_rline(E, r0), 0, E->nl - 1), j = E->wrap ? r0 - cui__ed_row_of_line(E, line) : 0, n = 0;
    int W = E->wrap ? E->wcols : 0;
    for (int r = r0; n < cap && line < E->nl; r++) {
        cui__mini_bar bar = *cui__mini_bar_of(ui, st->mm, &src, L, json, line);
        int nr = E->wrap ? CUI_MAX(1, abs(cui__sq_get(ui, &st->wc->rows, line))) : 1;
        if (W > 0 && nr > 1) {   /* wrapped: the line's text cut over its rows */
            int ind = bar.ind, room = CUI_MAX(1, W - ind), left = bar.len - j * room;
            bar.len = (uint8_t)CUI_CLAMP(left, 0, room);
        }
        y[n] = (float)(((double)r - g.top) * g.rh);
        b[n++] = bar;
        if (++j >= nr) { j = 0; line = cui__fold_next(st->fold, line + 1); }
    }
    cui__mini_paint *p = cui__frame_alloc(ui, sizeof *p);
    memset(p, 0, sizeof *p);
    p->n = n; p->y = y; p->b = b;
    p->rh = g.rh; p->vy = g.vy; p->vh = g.vh;
    p->cw = (CUI__MINI_W - 10) / (float)CUI__MINI_COLS;
    p->hot = f->mm_hot;
    cui__syntax_colors(ui, p->colors);
    for (int k = 0; k < CUI__TK_COUNT; k++) p->colors[k] = cui_alpha(p->colors[k], 0.8f);
    p->fg = cui_alpha(CUI_C(ui, FOREGROUND), dark ? 0.42f : 0.36f);
    p->view = cui_alpha(CUI_C(ui, FOREGROUND), dark ? 0.09f : 0.06f);
    p->view_hot = cui_alpha(CUI_C(ui, FOREGROUND), dark ? 0.15f : 0.11f);
    p->edge = CUI_C(ui, BORDER);
    p->sid = f->sid;
    ui->nodes[node].paint = cui__mini_paint_fn;
    ui->nodes[node].paint_data = p;
    cui__close(ui);   /* the row */
}

/* requests made from code since the last frame: select, go to, find */
static void cui__edf_requests(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    if (st->mcur) cui__edm_requests(st);   /* one cursor again, but for a select of the primary one */
    if (st->pend_edit) {
        int a = CUI_CLAMP(st->pend_es, 0, E->len), b = CUI_CLAMP(st->pend_ee, a, E->len);
        E->hint_cr = st->pend_cr ? 2 : 1; E->hint_nl = st->pend_nl + 1;
        E->hint_lb = st->pend_lb;   /* taken by the replace */
        st->pend_lb = NULL;
        bool ok;
        if (st->pend_prep) {
            cui_text_prepared *t = st->pend_prep;
            st->pend_prep = NULL;
            E->hint_cr = E->hint_nl = 0; free(E->hint_lb); E->hint_lb = NULL;
            ok = cui__ed_replace_prepared(E, a, b, t);
        } else ok = cui__ed_replace_x(E, a, b, st->pend_text, st->pend_n, 3, &st->pend_text);
        if (ok) {
            int m = e->cursor - a;   /* the new text's length: the caret is after it */
            e->last_edit = 0;
            int na = st->pend_sa < 0 ? a + m : CUI_MIN(st->pend_sa, E->len);
            int nc = st->pend_sc < 0 ? na : CUI_MIN(st->pend_sc, E->len);
            if (st->pend_sa < 0 && st->pend_sc >= 0) na = nc;
            e->anchor = na; e->cursor = e->last_cursor = nc;
        }
        ui->focus = f->lid;
        free(st->pend_text);
        st->pend_text = NULL;
        st->pend_edit = false;
    }
    if (st->pend_sel) {
        e->anchor = CUI_CLAMP(st->pend_a, 0, E->len);
        e->cursor = CUI_CLAMP(st->pend_c, 0, E->len);
        ui->focus = f->lid;
        E->reveal = E->center = true;
        st->pref_col = -1;
    }
    if (st->pend_goto) {
        int line = CUI_CLAMP(st->pend_line - 1, 0, E->nl - 1);
        e->cursor = e->anchor = cui__ed_pos(E, line, (float)CUI_MAX(0, st->pend_col - 1));
        ui->focus = f->lid;
        E->reveal = E->center = true;
        st->pref_col = -1;
    }
    if (st->pend_find) cui__ed_find_go(E, CUI_MIN(e->cursor, e->anchor), 1);
    st->pend_sel = st->pend_goto = st->pend_find = false;
}

/* the find and go to line bar: Ctrl+F and Ctrl+G open it, Escape in it closes it */
static void cui__edf_bar_keys(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    bool mine = ui->focus == f->lid || ui->focus == f->fid || ui->focus == f->rid || ui->focus == f->gid;
    bool k_find = cui__edk(ui, f->o, CUI_EDK_FIND, f->prim && cui_key_pressed(ui, CUI_KEY_F));
    bool k_rep = cui__edk(ui, f->o, CUI_EDK_REPLACE, f->prim && cui_key_pressed(ui, CUI_KEY_H));
    if (mine && (k_find || k_rep)) {
        bool rep = k_rep;   /* Ctrl+H shows the replace row, Ctrl+F hides it */
        int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
        const char *sel = s1 > s0 && s1 - s0 < (int)sizeof st->query ? cui__ed_span(E, s0, s1) : NULL;
        if (sel && !memchr(sel + s0, '\n', (size_t)(s1 - s0)))
            snprintf(st->query, sizeof st->query, "%.*s", s1 - s0, sel + s0);
        st->mode = 1;
        st->rep_show = rep && !E->ro;
        st->bar_focus = true;
        ui->kpressed[CUI_KEY_F] = ui->kpressed[CUI_KEY_H] = 0;
        if (f->o->keys)
            for (int j = 0; j < 2; j++) {
                ui->kpressed[f->o->keys->combo[CUI_EDK_FIND][j].key] = 0;
                ui->kpressed[f->o->keys->combo[CUI_EDK_REPLACE][j].key] = 0;
            }
    }
    if (mine && cui__edk(ui, f->o, CUI_EDK_GOTO_LINE, f->prim && cui_key_pressed(ui, CUI_KEY_G))) {
        st->mode = 2;
        st->go[0] = 0;
        st->bar_focus = true;
        ui->kpressed[CUI_KEY_G] = 0;
        if (f->o->keys) for (int j = 0; j < 2; j++) ui->kpressed[f->o->keys->combo[CUI_EDK_GOTO_LINE][j].key] = 0;
    }
    if ((ui->focus == f->fid || ui->focus == f->rid || ui->focus == f->gid) && cui_key_pressed(ui, CUI_KEY_ESCAPE)) {
        st->mode = 0;
        ui->focus = f->lid;
        ui->kpressed[CUI_KEY_ESCAPE] = 0;
    }
}

/* a press: on a scrollbar it grabs the thumb; in the gutter it selects lines; in the code it
 * places the caret, and a double or triple click selects a word or a line */
static CUI__COLD void cui__edf_press(cui__edf *f, int line, double col) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    cui_rect br = f->br;
    st->tab_free = false;
    if (f->over_vbar || f->over_hbar) {
        float at, len;
        if (f->over_vbar) {
            cui__ed_thumb(br.h - 6, br.h, f->max_sy, st->sy, &at, &len);
            float ty = br.y + 3 + at;
            st->bar_grab = ui->my >= ty && ui->my <= ty + len ? ui->my - ty : len * 0.5f;
            st->bar_drag = 1;
        } else {
            float track = br.w - f->gutter - 6 - (f->max_sy > 0 ? CUI__ED_BAR : 0);
            cui__ed_thumb(track, br.w - f->gutter, f->max_sx, st->sx, &at, &len);
            float tx = f->gx + 3 + at;
            st->bar_grab = ui->mx >= tx && ui->mx <= tx + len ? ui->mx - tx : len * 0.5f;
            st->bar_drag = 2;
        }
        return;
    }
    if (f->o->glyph_lane && ui->mx >= br.x + CUI__ED_LANE_X && ui->mx < br.x + CUI__ED_LANE_X + CUI__ED_LANE && line >= 0) {
        int ln = cui__ed_rline(E, line);     /* a press in the glyph lane: reported, nothing selected */
        if (ln >= 0 && ln < E->nl) { f->res->gutter_clicked = true; f->res->gutter_line = ln + 1; f->res->gutter_right = false; }
        return;
    }
    if (f->o->line_marks && f->o->line_mark_count > 0 && ui->mx < br.x + 9) {   /* a press on a change mark reports it and selects nothing */
        int ln = E->wrap ? cui__ed_line_of_row(E, line) : CUI_CLAMP(cui__ed_rline(E, line), 0, E->nl - 1);
        double row_y = (double)ui->my - (br.y + CUI__ED_INSET - st->sy);
        bool top_half = fmod(row_y / f->lh, 1.0) < 0.5;
        int hit = line >= 0 ? cui__gm_hit(f->o->line_marks, f->o->line_mark_count, ln, top_half) : -1;
        if (hit >= 0) { f->res->line_mark_clicked = true; f->res->line_mark_index = hit; return; }
    }
    if (st->mcur && cui__edm_press(f, line, col)) return;   /* Alt: a caret more, or a column */
    bool aff = false;
    int pos = cui__ed_rpick(E, line, ui->mx < f->gx ? 0 : col, &aff);
    int clicks = ui->click_count;
    st->drag = ui->mx < f->gx ? 3 : clicks >= 3 ? 3 : clicks == 2 ? 2 : 1;
    st->aff_pos = -1;
    if (st->drag == 1) {
        e->cursor = pos;
        if (!f->shift) e->anchor = pos;
        st->drag_a = st->drag_b = e->anchor;
        if (aff) st->aff_pos = pos;
    } else {
        int a, b;
        if (st->drag == 2) cui__ed_word_at(E, pos, &a, &b); else cui__ed_line_at(E, pos, &a, &b);
        st->drag_a = a; st->drag_b = b;
        e->anchor = a; e->cursor = b;
    }
    st->pref_col = -1;
    ui->caret_time = ui->time;
}

/* dragging a scrollbar's thumb */
static void cui__edf_bar_drag(cui__edf *f) {
    cui__ed_state *st = f->E->st;
    cui_ctx *ui = f->E->ui;
    cui_rect br = f->br;
    float at, len;
    if (st->bar_drag == 1) {
        cui__ed_thumb(br.h - 6, br.h, f->max_sy, st->sy, &at, &len);
        float t = (ui->my - br.y - 3 - st->bar_grab) / CUI_MAX(1.0f, br.h - 6 - len);
        st->sy = (double)cui__clampf(t, 0, 1) * f->max_sy;
    } else {
        float track = br.w - f->gutter - 6 - (f->max_sy > 0 ? CUI__ED_BAR : 0);
        cui__ed_thumb(track, br.w - f->gutter, f->max_sx, st->sx, &at, &len);
        float t = (ui->mx - f->gx - 3 - st->bar_grab) / CUI_MAX(1.0f, track - len);
        st->sx = (double)cui__clampf(t, 0, 1) * f->max_sx;
    }
    st->last_activity = ui->time;
}

/* dragging a selection, by characters, words or lines; past an edge the view scrolls,
 * faster further out */
static void cui__edf_drag_select(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    cui_rect br = f->br;
    float gx = f->gx, lh = f->lh, cw = f->cw;
    float top = br.y, bottom = br.y + br.h;
    if (ui->my < top || ui->my > bottom) {
        float dist = ui->my < top ? top - ui->my : ui->my - bottom;
        double step = (double)ui->dt * (double)lh * (8.0 + 10.0 * dist / lh);
        st->sy = CUI_MAX(0.0, CUI_MIN(f->max_sy, st->sy + (ui->my < top ? -step : step)));
        ui->animating = true;
    }
    if (st->drag != 3 && (ui->mx < gx || ui->mx > br.x + br.w)) {
        float dist = ui->mx < gx ? gx - ui->mx : ui->mx - (br.x + br.w);
        double step = (double)ui->dt * cw * (12.0 + 1.0 * dist);
        st->sx = CUI_MAX(0.0, CUI_MIN(f->max_sx, st->sx + (ui->mx < gx ? -step : step)));
        ui->animating = true;
    }
    float y0 = br.y + CUI__ED_INSET - (float)st->sy;
    int line = cui__edf_g_hit(f, (int)floor(((double)ui->my - y0) / lh));
    double col = ((double)ui->mx - gx - CUI__ED_GAP + st->sx) / cw;
    bool aff = false;
    int pos = cui__ed_rpick(E, line, st->drag == 3 ? 0 : col, &aff);
    if (line < 0) pos = 0;
    if (line >= cui__ed_rows(E)) pos = E->len;
    if (st->mcur && cui__edm_drag(f, line, col, pos)) return;   /* a column */
    int prev = e->cursor;
    if (st->drag == 1) { e->cursor = pos; st->aff_pos = aff && pos != 0 && pos != E->len ? pos : -1; }
    else {
        int a, b;
        if (st->drag == 2) cui__ed_word_at(E, pos, &a, &b); else cui__ed_line_at(E, pos, &a, &b);
        if (a < st->drag_a) { e->anchor = st->drag_b; e->cursor = a; }
        else { e->anchor = st->drag_a; e->cursor = CUI_MAX(b, st->drag_b); }
    }
    if (e->cursor != prev) { ui->caret_time = ui->time; E->reveal = true; }
}

/* the pointer: press, drags, the wheel */
static void cui__edf_pointer(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_ctx *ui = E->ui;
    cui_rect br = f->br;
    f->lr = cui__interact(ui, f->lid, CUI_IF_FOCUSABLE | CUI_IF_DRAG | CUI_IF_TEXT);
    f->gx = br.x + f->gutter;
    float y0 = br.y + CUI__ED_INSET - (float)st->sy;
    f->over_vbar = f->known && f->max_sy > 0 && ui->mx >= br.x + br.w - CUI__ED_BAR;
    f->max_sx = E->wrap ? 0.0 : CUI_MAX(0.0, (double)CUI_MAX(E->maxlen, 1) * f->cw + CUI__ED_GAP + 24 - f->code_w);
    f->over_hbar = f->known && f->max_sx > 0 && ui->my >= br.y + br.h - CUI__ED_BAR && ui->mx >= f->gx && !f->over_vbar;
    if (f->lr.hovered) cui__set_cursor(ui, (f->over_vbar || f->over_hbar || ui->mx < f->gx) ? CUI_CURSOR_ARROW : CUI_CURSOR_TEXT);
    if (f->known) {
        int line = cui__edf_g_hit(f, (int)floor(((double)ui->my - y0) / f->lh));
        double col = ((double)ui->mx - f->gx - CUI__ED_GAP + st->sx) / f->cw;
        bool on_text = f->lr.hovered && !f->over_vbar && !f->over_hbar && ui->mx >= f->gx && line >= 0 && !st->bar_drag;
        if (on_text) {                                   /* the byte under the pointer, for hover and Ctrl+click */
            bool aff = false;
            int pos = cui__ed_rpick(E, line, col, &aff);
            bool in_line = pos < E->len && cui__ed_ch(E, pos) != '\n' && cui__ed_ch(E, pos) != '\r';
            if (ui->mpressed[0] && (f->mods & (CUI_MOD_CTRL | CUI_MOD_SUPER)) && in_line) {
                f->res->ctrl_click = true;
                f->res->ctrl_click_offset = pos;
            }
            float dx = ui->mx - st->hov_mx, dy = ui->my - st->hov_my;
            if (dx * dx + dy * dy > 9.0f || ui->mdown[0]) { st->hov_mx = ui->mx; st->hov_my = ui->my; st->hov_t = ui->time; }
            else if (in_line && ui->time - st->hov_t >= 0.5) {
                f->res->hover = true;
                f->res->hover_offset = pos;
                f->res->hover_x = ui->mx;
                f->res->hover_y = ui->my;
            } else if (in_line) cui__wakeup_after(ui, (float)(0.5 - (ui->time - st->hov_t)) + 0.01f);
        } else {
            st->hov_mx = st->hov_my = -1e9f;            /* off the text: the rest starts again */
        }
        if (f->o->glyph_lane && f->lr.hovered && !f->over_hbar && !st->bar_drag && line >= 0 &&
            ui->mx >= br.x + CUI__ED_LANE_X && ui->mx < br.x + CUI__ED_LANE_X + CUI__ED_LANE) {
            int ln = cui__ed_rline(E, line);
            if (ln >= 0 && ln < E->nl) {
                f->lane_hover = ln;
                cui__set_cursor(ui, CUI_CURSOR_HAND);
                if (ui->mpressed[1]) { f->res->gutter_clicked = true; f->res->gutter_right = true; f->res->gutter_line = ln + 1; }
            }
        }
        if (ui->mpressed[1] && f->lr.hovered && !f->over_vbar && !f->over_hbar && !st->bar_drag && line >= 0 && !f->res->gutter_clicked) {
            int ln = cui__ed_rline(E, line);   /* a right press on a line: reported for a context menu */
            if (ln >= 0 && ln < E->nl) {
                bool aff = false;
                f->res->context_clicked = true;
                f->res->context_gutter = ui->mx < f->gx;
                f->res->context_line = ln + 1;
                f->res->context_offset = ui->mx < f->gx ? -1 : cui__ed_rpick(E, line, col, &aff);
                f->res->context_x = ui->mx;
                f->res->context_y = ui->my;
            }
        }
        bool fold_hit = f->o->folding && cui__edf_fold_pointer(f, line);   /* a press on a fold marker or box: that only */
        if (f->lr.hovered && ui->mpressed[0] && !fold_hit) cui__edf_press(f, line, col);
        if (st->bar_drag && f->lr.active && ui->mdown[0]) cui__edf_bar_drag(f);
        if (st->drag && f->lr.active && ui->mdown[0] && !ui->mpressed[0]) cui__edf_drag_select(f);
    }
    if (!ui->mdown[0]) st->drag = st->bar_drag = 0;
    /* Reject a stale trajectory after switching tabs, typing, a minimap
     * jump, a modal or a drag. Pointer hits use the last presented offset. */
    bool glide = ui->smooth_motion && ui->theme.motion > 0 && !ui->autoscroll.active &&
                 !ui->mdown[0] && !ui->mpressed[1] && !ui->prev_modal.id && !E->reveal;
    double sideways = 0;
    if (ui->glide.id == f->sid && (!glide || ui->glide.frame + 1 != ui->frame ||
        ui->glide.position != st->sy || ui->glide.typed != ui->typed_seq)) ui->glide.id = 0;
    if (ui->scroll_target == f->sid && (ui->scroll_dy != 0 || ui->scroll_dx != 0)) {
        float dy = ui->scroll_dy, dx = ui->scroll_dx;
        if (f->shift && dx == 0) { dx = dy; dy = 0; }
        double delta = -(double)dy * f->lh * 3;
        if (dy && glide && !ui->precise_wheel) {
            if (ui->glide.id != f->sid || (ui->glide.target - st->sy) * delta < 0) {
                ui->glide.target = st->sy;
                ui->glide.speed = 0;
            }
            ui->glide.id = f->sid;
            ui->glide.typed = ui->typed_seq;
            ui->glide.target += delta;
        } else {
            if (ui->glide.id == f->sid) ui->glide.id = 0;
            st->sy += delta;
        }
        sideways = -(double)dx * 44;
        if (sideways && ui->horizontal_owner != f->sid) {
            ui->horizontal_owner = f->sid;
            ui->horizontal_glide.frame = 0;
        }
        st->last_activity = ui->time;
        ui->scroll_dy = ui->scroll_dx = 0;   /* consumed */
    }
    if (ui->horizontal_owner == f->sid) {
        if (!glide) {
            st->sx += sideways;
            ui->horizontal_owner = 0;
        } else {
            st->sx = cui_scroll_advance(ui, &ui->horizontal_glide, st->sx, sideways, f->max_sx);
            if (st->sx == ui->horizontal_glide.target) ui->horizontal_owner = 0;
        }
    }
    if (ui->glide.id == f->sid) {
        ui->glide.target = CUI_CLAMP(ui->glide.target, 0.0, f->max_sy);
        st->sy = cui__glide_step(ui, st->sy, ui->glide.target, &ui->glide.speed);
        ui->glide.position = st->sy;
        ui->glide.frame = ui->frame;
        if (st->sy == ui->glide.target) ui->glide.id = 0;
    }
}

/* caret motion: arrows (by character, word or line end), up and down keeping the column,
 * pages, Home, End, select all. Reports the vertical motion. */
static void cui__edf_move_keys(cui__edf *f, int *vmove_out, int *vpage_out) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    bool shift = f->shift, word_mod = f->word_mod, line_mod = f->line_mod;
    bool whole = (f->mods & (CUI_MOD_CTRL | CUI_MOD_SUPER)) != 0;
    int view_lines = CUI_MAX(1, (int)(f->view_h / f->lh) - 1);
    for (int rep = ui->kpressed[CUI_KEY_LEFT]; rep > 0; rep--) {
        int s0 = CUI_MIN(e->cursor, e->anchor);
        if (!shift && e->cursor != e->anchor && !word_mod && !line_mod) { cui__ed_move(E, s0, false); continue; }
        int line = cui__ed_line_of(E, e->cursor);
        cui__ed_move(E, line_mod ? cui__ed_first_text(E, line) : word_mod ? cui__ed_word_left(E, e->cursor) : cui__ed_prev(E, e->cursor), shift);
    }
    for (int rep = ui->kpressed[CUI_KEY_RIGHT]; rep > 0; rep--) {
        int s1 = CUI_MAX(e->cursor, e->anchor);
        if (!shift && e->cursor != e->anchor && !word_mod && !line_mod) { cui__ed_move(E, s1, false); continue; }
        int line = cui__ed_line_of(E, e->cursor);
        cui__ed_move(E, line_mod ? cui__ed_end(E, line) : word_mod ? cui__ed_word_right(E, e->cursor) : cui__ed_next(E, e->cursor), shift);
    }
    int vmove = (int)ui->kpressed[CUI_KEY_DOWN] - (int)ui->kpressed[CUI_KEY_UP];
    int vpage = (int)ui->kpressed[CUI_KEY_PAGE_DOWN] - (int)ui->kpressed[CUI_KEY_PAGE_UP];
    if (line_mod && vmove) cui__ed_move(E, vmove < 0 ? 0 : E->len, shift);
    else if ((vmove || vpage) && E->wrap) {
        int col, row = cui__ed_vrow(E, e->cursor, &col), total = cui__ed_total_rows(E);
        if (st->pref_col < 0) st->pref_col = col;
        int target = row + vmove + vpage * view_lines, keep = st->pref_col;
        if (vpage) st->sy += (double)(CUI_CLAMP(target, 0, total - 1) - row) * f->lh;
        if (target < 0) cui__ed_move(E, 0, shift);
        else if (target >= total) cui__ed_move(E, E->len, shift);
        else {
            bool aff;
            int pos = cui__ed_vpick(E, target, (double)keep, &aff);
            cui__ed_move(E, pos, shift);
            if (aff) st->aff_pos = pos;
        }
        st->pref_col = keep;
    }
    else if (vmove || vpage) {   /* by rows: folded lines are stepped over */
        int line = cui__ed_lrow(E, cui__ed_line_of(E, e->cursor)), rows = cui__ed_rows(E);
        if (st->pref_col < 0) st->pref_col = cui__ed_caret_col(E, e->cursor);
        int target = line + vmove + vpage * view_lines;
        int keep = st->pref_col;
        if (vpage) st->sy += (double)(CUI_CLAMP(target, 0, rows - 1) - line) * f->lh;
        if (target < 0) cui__ed_move(E, 0, shift);
        else if (target >= rows) cui__ed_move(E, cui__ed_end(E, cui__fold_prev(st->fold, E->nl - 1)), shift);   /* the end of the last line shown */
        else cui__ed_move(E, cui__ed_pos(E, cui__ed_rline(E, target), (double)keep), shift);
        st->pref_col = keep;
    }
    if ((E->wrap && !whole) && (cui_key_pressed(ui, CUI_KEY_HOME) || cui_key_pressed(ui, CUI_KEY_END))) {
        /* the start and end of the row; Home again goes on to the line's start */
        bool home = cui_key_pressed(ui, CUI_KEY_HOME);
        cui__ed_lr R;
        int line = cui__ed_line_of(E, e->cursor), j;
        cui__ed_lr_at(E, line, e->cursor, st->aff_pos == e->cursor, &R, &j);
        int rs = R.rs[j - R.j0], to, ft = cui__ed_first_text(E, line);
        bool aff = false;
        if (home) to = j > 0 ? (e->cursor == rs ? R.ls : rs) : (e->cursor == ft ? R.ls : ft);
        else { to = R.rs[j - R.j0 + 1]; aff = j + 1 < R.n; }
        cui__ed_move(E, to, shift);
        if (aff) st->aff_pos = to;
    }
    else if (cui_key_pressed(ui, CUI_KEY_HOME)) {
        int line = cui__ed_line_of(E, e->cursor), ft = cui__ed_first_text(E, line);
        cui__ed_move(E, whole ? 0 : e->cursor == ft ? cui__ed_ls(E, line) : ft, shift);
    }
    if (!(E->wrap && !whole) && cui_key_pressed(ui, CUI_KEY_END)) cui__ed_move(E, whole ? E->len : cui__ed_end(E, cui__ed_line_of(E, e->cursor)), shift);
    if (cui__edk(ui, f->o, CUI_EDK_SELECT_ALL, f->prim && cui_key_pressed(ui, CUI_KEY_A))) { e->anchor = 0; e->cursor = E->len; }
    *vmove_out = vmove; *vpage_out = vpage;
}

/* Backspace: the selection, or back a character, a word, to the line start, or in the
 * indentation to the previous tab stop */
static void cui__edf_backspace(cui__edf *f) {
    cui__ed *E = f->E;
    cui_edit_state *e = &E->st->ed;
    for (int rep = E->ui->kpressed[CUI_KEY_BACKSPACE]; rep > 0; rep--) {
        int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
        if (s1 > s0) { cui__ed_replace(E, s0, s1, "", 0, 3); continue; }
        if (s0 == 0) continue;
        int line = cui__ed_line_of(E, s0), ls = cui__ed_ls(E, line), to = cui__ed_prev(E, s0);
        const char *buf = cui__ed_span(E, ls, s0);
        if (f->word_mod) to = cui__ed_word_left(E, s0);
        else if (f->line_mod) to = ls;
        else if (s0 > ls && cui__ed_first_text(E, line) >= s0 && buf[s0 - 1] == ' ') {
            int col = cui__ed_col(buf, ls, s0, E->tab), stop = (col - 1) / E->tab * E->tab;
            to = s0;
            while (to > ls && buf[to - 1] == ' ' && cui__ed_col(buf, ls, to - 1, E->tab) >= stop) to--;
        }
        cui__ed_replace(E, to, s0, "", 0, 2);
    }
}

/* editing keys (not read only): paste, undo and redo, Backspace, Delete, Enter, Tab, typing */
static void cui__edf_edit_keys(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    bool shift = f->shift, prim = f->prim;
    int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
    if (cui__edk(ui, f->o, CUI_EDK_PASTE, prim && cui_key_pressed(ui, CUI_KEY_V)) && ui->platform.get_clipboard) {
        const char *clip = ui->platform.get_clipboard(ui->platform.user);
        if (clip && *clip) {
            cui__ed_replace(E, s0, s1, clip, (int)strlen(clip), 3);
            e->last_edit = 0;   /* typing after a paste is its own step */
        }
    }
    bool undo = cui__edk(ui, f->o, CUI_EDK_UNDO, prim && !shift && cui_key_pressed(ui, CUI_KEY_Z));
    bool redo = cui__edk(ui, f->o, CUI_EDK_REDO, prim && ((shift && cui_key_pressed(ui, CUI_KEY_Z)) || cui_key_pressed(ui, CUI_KEY_Y)));
    if ((undo || redo) && cui__ed_undo(E, redo)) {
        E->changed = E->reveal = true;
        st->pref_col = -1;
    }
    cui__edf_backspace(f);
    for (int rep = ui->kpressed[CUI_KEY_DELETE]; rep > 0; rep--) {
        s0 = CUI_MIN(e->cursor, e->anchor); s1 = CUI_MAX(e->cursor, e->anchor);
        if (s1 > s0) { cui__ed_replace(E, s0, s1, "", 0, 3); continue; }
        if (s0 >= E->len) continue;
        int to = f->word_mod ? cui__ed_word_right(E, s0) : cui__ed_next(E, s0);
        cui__ed_replace(E, s0, to, "", 0, 2);
        e->cursor = e->anchor = e->last_cursor = s0;
    }
    for (int rep = ui->kpressed[CUI_KEY_ENTER]; rep > 0 && !prim; rep--) cui__ed_newline(E, f->lang_kind);
    if (cui_key_pressed(ui, CUI_KEY_TAB) && !(f->mods & CUI_MOD_CTRL)) {
        s0 = CUI_MIN(e->cursor, e->anchor); s1 = CUI_MAX(e->cursor, e->anchor);
        bool item = false;
        if (f->lang_kind == 3 && s1 == s0) {   /* a list item indents as a line, wherever the caret is */
            int ln = cui__ed_line_of(E, s0);
            cui__ed_mdi it;
            int ls, le;
            const char *s = cui__ed_line(E, ln, &ls, &le);
            item = cui__ed_md_item(s, ls, le, &it);
        }
        if (shift || s1 > s0 || item) cui__ed_indent(E, shift);
        else {
            int col = cui__ed_caret_col(E, s0), n = E->use_tabs ? 1 : E->tab - col % E->tab;
            char sp[17];
            memset(sp, E->use_tabs ? '\t' : ' ', sizeof sp);
            cui__ed_replace(E, s0, s0, sp, n, 3);
        }
    }
    if (ui->text_in_len > 0 && !(prim && !(f->mods & CUI_MOD_ALT))) cui__ed_type(E, ui->text_in, ui->text_in_len, f->lang_kind);
}

/* the keyboard while the lines have focus */
static void cui__edf_keys(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    ui->edit = e;   /* cui_wants_keyboard, caret blink wakeups */
#if defined(__APPLE__)
    f->word_mod = (f->mods & CUI_MOD_ALT) != 0; f->line_mod = (f->mods & CUI_MOD_SUPER) != 0;
#else
    f->word_mod = (f->mods & CUI_MOD_CTRL) != 0; f->line_mod = false;
#endif
    int before_c = e->cursor, before_a = e->anchor;
    /* the edit menu's command for this editor: through the keys' own paths (cui__edk), Delete as the Delete key on a
     * selection; the key state is put back after, so nothing later in the frame sees it */
    static const int edk_of[] = { 0, CUI_EDK_UNDO + 1, CUI_EDK_REDO + 1, CUI_EDK_CUT + 1, CUI_EDK_COPY + 1, CUI_EDK_PASTE + 1, 0, CUI_EDK_SELECT_ALL + 1 };
    int em_cmd = cui__edit_cmd_take(ui, f->lid);
    int del_keys = ui->kpressed[CUI_KEY_DELETE];
    bool em_del = em_cmd == CUI_EDIT_DELETE && e->cursor != e->anchor && !E->ro;
    if (em_del) ui->kpressed[CUI_KEY_DELETE] = 1;
    ui->em.edk = em_cmd > 0 && em_cmd < CUI_COUNTOF(edk_of) ? edk_of[em_cmd] : 0;
    if (f->o->ghost) { cui__edf_ghost(f); if (f->g_on) cui__edf_ghost_keys(f); }   /* the ghost's keys first */
    for (int k = CUI_KEY_NONE + 1; k < CUI_KEY_COUNT; k++)
        if (ui->kpressed[k] && k != CUI_KEY_TAB && k != CUI_KEY_ESCAPE) st->tab_free = false;
    if (ui->text_in_len > 0) st->tab_free = false;
    if (st->mcur && cui__edm_keys(f)) { before_c = e->cursor; before_a = e->anchor; ui->caret_time = ui->time; }   /* several cursors: their keys first */
    int vmove, vpage;
    cui__edf_move_keys(f, &vmove, &vpage);
    if (st->fold) cui__edf_fold_skip(f, before_c);   /* the caret steps over folded lines */
    /* clipboard: without a selection, copy and cut take the whole line */
    int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor);
    bool k_copy = cui__edk(ui, f->o, CUI_EDK_COPY, f->prim && cui_key_pressed(ui, CUI_KEY_C));
    bool k_cut = cui__edk(ui, f->o, CUI_EDK_CUT, f->prim && cui_key_pressed(ui, CUI_KEY_X));
    if (k_copy || k_cut) {
        int a = s0, b = s1;
        if (a == b) cui__ed_line_at(E, a, &a, &b);
        if (b > a && ui->platform.set_clipboard) {
            char *c = cui__frame_alloc(ui, (size_t)(b - a) + 1);
            cui__ed_read(E, a, b, c);
            ui->platform.set_clipboard(ui->platform.user, c);
        }
        if (k_cut && b > a) cui__ed_replace(E, a, b, "", 0, 3);
    }
    if (!E->ro) cui__edf_edit_keys(f);
    if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) {
        if (st->mode) st->mode = 0;
        else if (e->cursor != e->anchor) e->anchor = e->cursor;
        else st->tab_free = true;   /* the next Tab leaves the editor */
    }
    if (e->cursor != before_c || e->anchor != before_a || E->changed) {
        ui->caret_time = ui->time;
        if (vmove == 0 && vpage == 0) st->pref_col = -1;
    }
    if (!E->ro && !st->tab_free) ui->tab_owner = f->lid;
    ui->em.edk = 0;
    if (em_del) ui->kpressed[CUI_KEY_DELETE] = (unsigned char)del_keys;
}

/* a toggle in the find row: Aa, W, .* */
static bool cui__edf_toggle(cui_ctx *ui, cui_button_opts *bo, const char *label, const char *tip, bool on) {
    bo->selected = on; bo->tooltip = tip;
    bool hit = cui_button_ex(ui, label, bo);
    ui->nodes[ui->last_node].w = CUI_PX(26); ui->nodes[ui->last_node].h = CUI_PX(26);
    bo->selected = false;
    return hit;
}

/* the find bar's field, the toggles, the match count and the previous and next buttons;
 * the number of matches */
static int cui__edf_build_find(cui__edf *f, cui_input_opts *io, cui_button_opts *bo, bool narrow) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    bool shift = f->shift, rep = st->rep_show && !E->ro;
    if (st->bar_focus) { ui->focus = f->fid; ui->tf_select_all = f->fid; st->bar_focus = false; }
    io->placeholder = "Find";
    io->icon = narrow ? NULL : CUI_ICON_SEARCH;
    cui__ed_q Q = cui__ed_q_of(st);
    io->error = cui__ed_q_bad(&Q);
    int fl = cui_input_ex(ui, "find", st->query, sizeof st->query, io);
    io->error = NULL;
    Q = cui__ed_q_of(st);
    int s0 = CUI_MIN(e->cursor, e->anchor);
    if (fl & CUI_CHANGED) cui__ed_find_go(E, s0, 1);   /* as you type, from where the selection starts */
    if (fl & CUI_SUBMITTED) {
        if (rep && f->prim && (f->mods & (CUI_MOD_ALT | CUI_MOD_SHIFT))) cui__ed_replace_all(E, st->repl);
        else cui__ed_find_go(E, shift ? s0 : s0 + (e->cursor != e->anchor ? 1 : 0), shift ? -1 : 1);
    }
    bool tg = false;
    if (cui__edf_toggle(ui, bo, "Aa", "Match case", st->f_case)) { st->f_case = !st->f_case; tg = true; }
    if (cui__edf_toggle(ui, bo, "W", "Whole word", st->f_word)) { st->f_word = !st->f_word; tg = true; }
    if (cui__edf_toggle(ui, bo, ".*", "Regular expression", st->f_rx)) { st->f_rx = !st->f_rx; tg = true; }
    if (f->o->find_extra_icon) {
        bo->tooltip = f->o->find_extra_tooltip;
        if (cui_icon_button_ex(ui, f->o->find_extra_icon, bo)) f->res->find_extra_clicked = true;
        ui->nodes[ui->last_node].w = CUI_PX(26); ui->nodes[ui->last_node].h = CUI_PX(26);
        bo->tooltip = NULL;
    }
    Q = cui__ed_q_of(st);
    s0 = CUI_MIN(e->cursor, e->anchor);
    if (tg) cui__ed_find_go(E, s0, 1);
    /* the count, and which match the selection is */
    int index, total;
    bool on_match;
    int s1 = CUI_MAX(e->cursor, e->anchor);
    bool partial;
    total = cui__ed_count(E, &Q, s0, s1, &index, &on_match, &partial);
    int qn = Q.qn;
    if (on_match) index++;
    f->res->find_matches = total;
    f->res->find_case = st->f_case; f->res->find_word = st->f_word; f->res->find_regex = st->f_rx;
    f->res->find_index = on_match ? index : 0;
    const char *more = partial ? "+" : "";   /* a big text still being counted */
    const char *label = st->rjob ? cui__frame_printf(ui, narrow ? "%d%%" : "Replacingâ¦ %d%%",   /* Replace all at work on another thread */
                                                     (int)((double)cui__ed_atomic(&st->rjob->progress, 0) * 100.0 / CUI_MAX(1, E->len)))
                      : qn == 0 ? "" : narrow ? (on_match ? cui__frame_printf(ui, "%d/%d%s", index, total, more) : cui__frame_printf(ui, "%d%s", total, more))
                      : total == 0 && !partial ? "No results" : on_match ? cui__frame_printf(ui, "%d of %d%s", index, total, more)
                      : cui__frame_printf(ui, "%d%s match%s", total, more, total == 1 && !partial ? "" : "es");
    if (*label) {
        int t = cui__text_node(ui, label, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), total ? CUI_C(ui, TEXT_SECONDARY) : CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[t].flags |= CUI_NF_TABULAR;
        ui->nodes[t].line_height = 1.3f;
        ui->nodes[t].pad[1] = ui->nodes[t].pad[3] = 4;
    }
    bo->disabled = total == 0;
    bo->tooltip = "Previous match"; bo->shortcut = "Shift Enter";
    if (cui_icon_button_ex(ui, CUI_ICON_CHEVRON_UP, bo)) cui__ed_find_go(E, s0, -1);
    ui->nodes[ui->last_node].w = CUI_PX(26); ui->nodes[ui->last_node].h = CUI_PX(26);
    bo->tooltip = "Next match"; bo->shortcut = "Enter";
    if (cui_icon_button_ex(ui, CUI_ICON_CHEVRON_DOWN, bo)) cui__ed_find_go(E, s0 + (s1 > s0 ? 1 : 0), 1);
    ui->nodes[ui->last_node].w = CUI_PX(26); ui->nodes[ui->last_node].h = CUI_PX(26);
    bo->disabled = false;
    return total;
}

/* the replace row under the find row: the field, Replace and Replace all */
static void cui__edf_build_replace(cui__edf *f, cui_input_opts *io, cui_button_opts *bo, bool narrow, int total) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_ctx *ui = E->ui;
    io->placeholder = "Replace";
    io->icon = NULL;
    int fl = cui_input_ex(ui, "replace", st->repl, sizeof st->repl, io);
    if (fl & CUI_SUBMITTED) {
        if (f->prim && (f->mods & (CUI_MOD_ALT | CUI_MOD_SHIFT))) cui__ed_replace_all(E, st->repl);
        else cui__ed_replace_one(E, st->repl);
    }
    bo->disabled = total == 0 || st->rjob;   /* not while Replace all is at work */
    bo->variant = CUI_BUTTON_SECONDARY;
    bo->tooltip = "Replace this match and go to the next"; bo->shortcut = "Enter";
    if (cui_button_ex(ui, "Replace", bo)) cui__ed_replace_one(E, st->repl);
    bo->tooltip = "Replace every match"; bo->shortcut = "Ctrl Alt Enter";
    if (cui_button_ex(ui, narrow ? "All" : "Replace all", bo)) cui__ed_replace_all(E, st->repl);
    bo->disabled = false;
    bo->variant = CUI_BUTTON_GHOST;
    bo->tooltip = bo->shortcut = NULL;
}

/* the go to line field: "line" or "line:column" */
static void cui__edf_build_goto(cui__edf *f, cui_input_opts *io, bool narrow) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    if (st->bar_focus) { ui->focus = f->gid; ui->tf_select_all = f->gid; st->bar_focus = false; }
    io->placeholder = narrow ? "Go to line" : cui__frame_printf(ui, "Go to line, 1 to %d", E->nl);
    io->icon = narrow ? NULL : CUI_ICON_ARROW_DOWN;
    int fl = cui_input_ex(ui, "goto", st->go, sizeof st->go, io);
    if (!(fl & CUI_SUBMITTED)) return;
    char *end = NULL;
    long line = strtol(st->go, &end, 10), col = 1;
    if (end && *end == ':') col = strtol(end + 1, NULL, 10);
    if (end != st->go) {
        line = CUI_CLAMP(line, 1, E->nl);
        e->cursor = e->anchor = cui__ed_pos(E, (int)line - 1, (float)CUI_MAX(0, col - 1));
        E->reveal = E->center = true;
        st->pref_col = -1;
        st->mode = 0;
        ui->focus = f->lid;
    }
}

/* the bar above the lines: find or go to line, and a close button */
static void cui__edf_build_bar(cui__edf *f) {
    cui__ed_state *st = f->E->st;
    cui_ctx *ui = f->E->ui;
    bool narrow = f->known && f->br.w < 360;   /* a phone: a shorter count, no search icon */
    int bar = cui__node_new(ui, 0);
    cui_node *bn = &ui->nodes[bar];
    bn->dir = CUI_COLUMN; bn->gap = 4;
    bn->w = CUI_FILL;
    bn->pad[0] = bn->pad[2] = 6; bn->pad[1] = 6; bn->pad[3] = 6;
    bn->bg = CUI_C(ui, SURFACE);
    cui__open(ui, bar);
    cui_push_id(ui, f->id_str);
    int row = cui__node_new(ui, 0);
    cui_node *rn = &ui->nodes[row];
    rn->dir = CUI_ROW; rn->align = CUI_ALIGN_CENTER; rn->gap = 4; rn->w = CUI_FILL;
    cui__open(ui, row);
    cui_input_opts io;
    memset(&io, 0, sizeof io);
    io.size = CUI_SIZE_SM;
    io.width = CUI_FILL;
    cui_button_opts bo;
    memset(&bo, 0, sizeof bo);
    bo.size = CUI_SIZE_SM;
    bo.variant = CUI_BUTTON_GHOST;
    int total = 0;
    if (st->mode == 1) total = cui__edf_build_find(f, &io, &bo, narrow);
    else cui__edf_build_goto(f, &io, narrow);
    bo.tooltip = "Close"; bo.shortcut = "Esc";
    if (cui_icon_button_ex(ui, CUI_ICON_X, &bo)) { st->mode = 0; ui->focus = f->lid; }
    ui->nodes[ui->last_node].w = CUI_PX(26); ui->nodes[ui->last_node].h = CUI_PX(26);
    cui__close(ui);   /* the row */
    if (st->mode == 1 && st->rep_show && !f->E->ro) {
        int row2 = cui__node_new(ui, 0);
        cui_node *r2 = &ui->nodes[row2];
        r2->dir = CUI_ROW; r2->align = CUI_ALIGN_CENTER; r2->gap = 4; r2->w = CUI_FILL;
        cui__open(ui, row2);
        bo.tooltip = bo.shortcut = NULL;
        cui__edf_build_replace(f, &io, &bo, narrow, total);
        cui__close(ui);
    }
    cui_pop_id(ui);
    cui__close(ui);
    int hl = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
    ui->nodes[hl].bg = CUI_C(ui, BORDER);
}

/* follow the caret, then keep the scroll in range */
static void cui__edf_follow_caret(cui__edf *f) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    float cw = f->cw, lh = f->lh, code_w = f->code_w;
    double view_h = f->view_h;
    if (E->changed || f->g_cn != f->g_n || f->fold_moved) {
        f->content_h = (double)(cui__ed_rows(E) + f->g_n) * lh;
        f->g_cn = f->g_n;
        f->max_sy = CUI_MAX(0.0, f->content_h - view_h);
        f->max_sx = E->wrap ? 0.0 : CUI_MAX(0.0, (double)CUI_MAX(E->maxlen, 1) * cw + CUI__ED_GAP + 24 - code_w);
    }
    f->caret_line = cui__ed_line_of(E, e->cursor);
    f->caret_col = cui__ed_col_at(E, f->caret_line, e->cursor);
    if (E->wrap) { f->caret_row = cui__ed_vrow(E, e->cursor, &f->caret_vcol); st->sx = 0; }
    else { f->caret_vcol = f->caret_col; f->caret_row = cui__ed_lrow(E, f->caret_line); }
    /* a line wider than the longest in bytes (tabs) still scrolls into reach */
    if (!E->wrap) f->max_sx = CUI_MAX(f->max_sx, (double)f->caret_col * cw + CUI__ED_GAP + 24 - code_w);
    if (f->g_on && !E->wrap) {   /* the ghost's lines reach as far as they go */
        int w = CUI_MAX(cui__ed_col_at(E, f->caret_line, cui__ed_end(E, f->caret_line)) + f->g_cols, f->g_wide);
        f->max_sx = CUI_MAX(f->max_sx, (double)w * cw + CUI__ED_GAP + 24 - code_w);
    }
    if (E->reveal) {
        double cy = (double)f->caret_row * lh;
        bool out = cy < st->sy || cy + lh > st->sy + view_h;
        if (E->center && out) {   /* whole lines: none cut at the top */
            double k = floor((cy - view_h * 0.5) / lh + 0.5);
            st->sy = k > 0 ? k * lh + CUI__ED_INSET : 0;
        }
        else if (cy < st->sy) st->sy = cy;
        else if (cy + lh > st->sy + view_h) st->sy = cy + lh - view_h;
        double cx = (double)f->caret_col * cw, margin = CUI_MIN(cw * 4, code_w * 0.25f);
        if (E->wrap) cx = 0;   /* nothing to scroll sideways */
        else {
            if (cx < st->sx + margin) st->sx = cx - margin;
            if (cx > st->sx + code_w - margin) st->sx = cx - code_w + margin;
            if (E->center && (cx < st->sx || cx > st->sx + code_w)) st->sx = cx - code_w * 0.5f;
        }
    }
    st->sy = CUI_MAX(0.0, CUI_MIN(f->max_sy, st->sy));
    st->sx = CUI_MAX(0.0, CUI_MIN(f->max_sx, st->sx));
}

/* the editor's lines: one node whose paint draws the lines in view, copied into frame memory */
static void cui__edf_build_lines(cui__edf *f, const cui__lang *L, bool json, bool dark) {
    cui__ed *E = f->E;
    cui__ed_state *st = E->st;
    cui_edit_state *e = &st->ed;
    cui_ctx *ui = E->ui;
    float lh = f->lh, cw = f->cw;
    bool focused = f->focused;
    int body = cui__node_new(ui, f->lid);
    cui_node *bdn = &ui->nodes[body];
    bdn->w = CUI_FILL; bdn->h = CUI_FILL;
    cui__mark_interactive(ui, body, CUI_IF_FOCUSABLE | CUI_IF_DRAG);
    cui__ed_paint *p = cui__frame_alloc(ui, sizeof *p);
    memset(p, 0, sizeof *p);
    p->sid = f->sid;
    const cui__fold *F = st->fold && st->fold->vn ? st->fold : NULL;   /* folded lines: the lines in view are not one run */
    int first, last, vr0 = 0, vr1 = 0;   /* (the rows in view) */
    for (int pass = 0;; pass++) {
        double v0 = floor((st->sy - CUI__ED_INSET) / lh), v1 = ceil((st->sy + f->view_h + 2 * CUI__ED_INSET) / lh) + 1;
        if (f->g_n) { v0 = cui__edf_g_real(f, v0); v1 = cui__edf_g_real(f, v1); }   /* rows on screen to rows of the text */
        first = (int)CUI_MAX(0.0, v0);
        last = (int)CUI_MIN((double)cui__ed_rows(E), v1);
        if (first > last) first = last;
        vr0 = first; vr1 = last;
        if (!E->wrap) {
            if (F) { last = last > first ? cui__fold_line(F, last - 1) + 1 : cui__fold_line(F, first); first = CUI_MIN(cui__fold_line(F, first), last); }
            break;
        }
        /* the rows in view are found; from here on lines */
        last = last > first ? cui__ed_line_of_row(E, last - 1) + 1 : first;
        first = CUI_MIN(cui__ed_line_of_row(E, first), last);
        /* lines whose rows were a guess are counted, which moves the ones below: again */
        if (pass == 3 || !(F ? cui__ed_fold_count(E, first, last) : cui__ed_wrap_count(E, first, last))) break;
        f->content_h = (double)(cui__ed_total_rows(E) + f->g_n) * lh;
        f->max_sy = CUI_MAX(0.0, f->content_h - f->view_h);
        st->sy = CUI_MIN(st->sy, f->max_sy);
    }
    int *lnv = F ? cui__ed_fold_shown(E, first, last, vr1 - vr0 + 2, &p->count) : NULL;   /* the lines shown among them */
    p->first = first; p->ln = lnv; p->nl = E->nl;
    if (!lnv) p->count = last - first;
    p->row0 = E->wrap ? 0 : vr0;
    p->vc0 = (int)floor(st->sx / cw) - 1;
    p->vc1 = (int)ceil((st->sx + f->code_w + CUI__ED_GAP) / cw) + 1;
    p->cb = E->wrap ? 0 : CUI_MAX(0, p->vc0);
    if (E->wrap) { p->vc0 = -1; p->vc1 = INT_MAX / 2; }   /* rows are cut to the view already */
    int n = CUI_MAX(1, p->count);
    int *ls = cui__frame_alloc(ui, sizeof(int) * (size_t)(p->count + 1) * 2), *lend = ls + p->count + 1;
    for (int k = 0; k <= p->count; k++) ls[k] = cui__ed_ls(E, k < p->count ? cui__ed_pln(p, k) : first + k);
    for (int k = 0; k < p->count; k++) lend[k] = lnv ? cui__ed_end(E, lnv[k]) : ls[k + 1] - 1;
    int a = ls[0], b = p->count > 0 ? lend[p->count - 1] : a;
    p->ls = ls; p->le = lend;
    int *wa = cui__frame_alloc(ui, sizeof(int) * (size_t)n * 3), *wb = wa + n, *wc = wb + n;
    bool *win = cui__frame_alloc(ui, sizeof(bool) * (size_t)n);
    const char **lt = cui__frame_alloc(ui, sizeof(char *) * (size_t)n);
    if (E->wrap) {
        cui__ed_lr *lr = cui__frame_alloc(ui, sizeof *lr * (size_t)n);
        int *lrow = cui__frame_alloc(ui, sizeof(int) * (size_t)n);
        for (int k = 0; k < p->count; k++) {   /* a very long line: only its rows in view (folded lines take none) */
            lrow[k] = k ? lrow[k - 1] + lr[k - 1].n : cui__ed_row_of_line(E, cui__ed_pln(p, 0));
            cui__ed_lr_range(E, cui__ed_pln(p, k), vr0 - lrow[k], vr1 - lrow[k], &lr[k]);
            if (lr[k].lng) {
                cui__ed_lr *R = &lr[k];
                R->rc = cui__frame_alloc(ui, sizeof(int) * (size_t)R->nr);
                for (int jj = 0; jj < R->nr; jj++) cui__ed_lrow_start(E, R->ls, R->le, R->j0 + jj, &R->rc[jj]);
            }
        }
        p->wrap = true; p->lr = lr; p->lrow = lrow;
    }
    p->caret_row = f->caret_row;
    size_t bytes = 0;
    for (int k = 0; k < p->count; k++) {
        int la = ls[k], le = lend[k];
        wa[k] = la; wb[k] = le; wc[k] = 0; win[k] = false;
        if (!cui__ed_long(la, le)) { bytes += (size_t)(le - la) + 1; continue; }
        int x, y;
        if (E->wrap) { x = p->lr[k].rs[0]; y = p->lr[k].rs[p->lr[k].nr]; }
        else { x = cui__ed_lc_find(E, la, le, (double)CUI_MAX(0, p->vc0 - 1), false); y = cui__ed_lc_find(E, la, le, (double)p->vc1 + 1, false); }
        x = CUI_MAX(la, x - CUI__ED_LC_MARGIN); y = CUI_MIN(le, y + CUI__ED_LC_MARGIN);
        x = cui__ed_safe_start(E, la, x);
        while (x < le && ((unsigned char)cui__ed_ch(E, x) & 0xC0) == 0x80) x++;
        wa[k] = x; wb[k] = y; win[k] = true;
        wc[k] = cui__ed_lc_col(E, la, le, x);
        bytes += (size_t)(y - x) + 1;
    }
    char *text = cui__frame_alloc(ui, bytes + 1);   /* a copy: the caller may change the buffer before painting */
    for (int k = 0; k < p->count; k++) {
        cui__ed_read(E, wa[k], wb[k], text);
        lt[k] = text - wa[k];
        text += wb[k] - wa[k] + 1;
    }
    p->lt = lt; p->wa = wa; p->wb = wb; p->wc = wc; p->win = win;
    p->lang = *L; p->json = json;
    if (cui__ed_states(E, L, L->multi || lnv ? last : first)) {   /* only down to the lines in view (folded: all of them, not one run) */
        /* The state before each line in view. While a job still finds them (cui__ed_states), a line
         * below the last one known takes it from the line above when that one has a state, else the
         * state it had before the edit when its text is the same (kept0 to kept1), else none: it draws
         * plain until the job is done. */
        const cui__ed_mc *mc = st->mc;
        int *mst = cui__frame_alloc(ui, sizeof(int) * (size_t)CUI_MAX(1, p->count));
        for (int k = 0; k < p->count; k++) {
            int j = cui__ed_pln(p, k);
            if (j <= mc->valid) mst[k] = cui__sq_get(ui, &st->mc->st, j);
            else if (k > 0 && mst[k - 1] >= 0 && !win[k - 1] && cui__ed_pln(p, k - 1) == j - 1) mst[k] = cui__ed_state_step(L, lt[k - 1], ls[k - 1], lend[k - 1], mst[k - 1]);
            else if (j >= mc->kept0 && j < mc->kept1) mst[k] = cui__sq_get(ui, &st->mc->st, j);
            else mst[k] = -1;
        }
        p->mst = mst;
        p->in_block = !L->multi && p->count > 0 && mst[0] > 0;
    }
    p->tab = E->tab;
    if (st->mcur) p->mx = cui__edm_view(f, a, b);
    p->cursor = e->cursor; p->anchor = e->anchor;
    p->caret_line = f->caret_line; p->caret_col = f->caret_vcol;
    p->focused = focused;
    p->show_line = focused || ui->focus == f->fid || ui->focus == f->gid;
    p->ro = E->ro;
    p->empty = E->len == 0;
    p->placeholder = f->o->placeholder;
    p->size = f->size; p->lh = lh; p->cw = cw; p->gutter = f->gutter;
    p->view_h = f->known ? f->br.h : 0;
    p->sy = st->sy; p->max_sy = f->max_sy;
    p->sx = st->sx; p->max_sx = f->max_sx;
    p->caret_phase = ui->time - ui->caret_time;
    p->br_line[0] = p->br_line[1] = p->br_row[0] = p->br_row[1] = -1;
    if (e->cursor == e->anchor && p->show_line && !f->o->plain) {
        int ba, bb;
        cui__ed_brackets(E, e->cursor, &ba, &bb);
        if (ba >= 0) {
            f->res->bracket = ba; f->res->bracket_match = bb;
            int pos[2] = { ba, bb };
            for (int m = 0; m < 2; m++) {
                p->br_line[m] = cui__ed_line_of(E, pos[m]);
                if (E->wrap) p->br_row[m] = cui__ed_vrow(E, pos[m], &p->br_col[m]);
                else p->br_col[m] = cui__ed_col_at(E, p->br_line[m], pos[m]);
                if (f->g_on && pos[m] >= e->cursor && (E->wrap ? p->br_row[m] : cui__ed_lrow(E, p->br_line[m])) == f->g_row) p->br_col[m] += f->g_cols;   /* after the ghost */
            }
        }
    }
    if (f->o->line_marks && f->o->line_mark_count > 0) {   /* the caller owns them for this frame: no copy */
        p->gm = f->o->line_marks; p->gm_n = f->o->line_mark_count;
        p->gm_col[0] = cui__tone_color(ui, CUI_TONE_SUCCESS); p->gm_col[1] = cui__tone_color(ui, CUI_TONE_INFO); p->gm_col[2] = cui__tone_color(ui, CUI_TONE_DANGER);
    }
    if (st->mode == 1 && st->query[0]) { p->fq = cui__ed_q_of(st); p->fq.q = cui__frame_strdup(ui, st->query, -1); }
    if (f->o->marks && f->o->mark_count > 0) {   /* the marks that reach the lines in view, copied: the caller owns them */
        const cui_text_mark *mk = f->o->marks;
        int n = f->o->mark_count, lo = 0, hi = n;
        while (lo < hi) { int m = lo + (hi - lo) / 2; if (mk[m].start < a - 4096) lo = m + 1; else hi = m; }   /* starts are sorted; marks are short */
        int k0 = lo, k1 = lo;
        while (k1 < n && mk[k1].start <= b) k1++;
        int c = 0;
        cui_text_mark *keep = cui__frame_alloc(ui, sizeof *keep * (size_t)CUI_MAX(1, k1 - k0));
        for (int k = k0; k < k1; k++) if (mk[k].end >= a) keep[c++] = mk[k];
        p->marks = keep; p->nmarks = c;
        for (int k = 0; k < 7; k++) {
            cui_color base = k == 0 ? (ui->accent == CUI_ACCENT_NEUTRAL ? cui_oklch(0.6f, 0.13f, 250, 1) : CUI_C(ui, ACCENT)) : ui->theme.colors[CUI_TOKEN_SERIES_1 + (k - 1)];
            p->mark_colors[k] = cui_alpha(base, dark ? 0.34f : 0.26f);
        }
        for (int k = 1; k < 9; k++) {
            cui_color c = cui__tone_color(ui, (cui_tone)k);
            p->tone_line[k] = c;
            p->tone_tint[k] = cui_alpha(c, dark ? 0.34f : 0.26f);
        }
    }
    cui__syntax_colors(ui, p->colors);
    cui_color fg = CUI_C(ui, FOREGROUND);
    cui_color acc = ui->accent == CUI_ACCENT_NEUTRAL ? cui_oklch(0.6f, 0.13f, 250, 1) : CUI_C(ui, ACCENT);
    p->num = cui_alpha(CUI_C(ui, TEXT_MUTED), 0.7f);
    p->num_on = CUI_C(ui, TEXT_SECONDARY);
    p->band = cui_alpha(fg, dark ? 0.05f : 0.04f);
    p->lane = f->o->glyph_lane;
    p->gg = f->o->glyphs; p->gg_n = f->o->glyphs ? CUI_MAX(0, f->o->glyph_count) : 0;
    p->exec_line = f->o->exec_line > 0 && f->o->exec_line <= E->nl ? f->o->exec_line - 1 : -1;
    p->lane_hover = f->lane_hover;
    if (p->lane || p->exec_line >= 0) {
        p->gl_red = cui__tone_color(ui, CUI_TONE_DANGER);
        p->gl_grey = cui_alpha(CUI_C(ui, TEXT_MUTED), 0.8f);
        p->gl_exec = cui__tone_color(ui, CUI_TONE_WARNING);
        p->exec_tint = cui_alpha(p->gl_exec, dark ? 0.16f : 0.22f);
        p->gl_bg = f->o->borderless ? CUI_C(ui, BACKGROUND)
                 : dark ? cui_mix(CUI_C(ui, SURFACE), CUI_C(ui, BACKGROUND), 0.4f) : CUI_C(ui, SURFACE_MUTED);   /* as the editor's own */
    }
    p->sel = cui_alpha(acc, ui->accent == CUI_ACCENT_NEUTRAL ? 0.28f : 0.26f);
    if (!focused && !p->show_line) p->sel = cui_alpha(fg, dark ? 0.12f : 0.08f);   /* resting: a quiet selection */
    p->match = cui_alpha(acc, 0.12f);
    p->match_edge = cui_alpha(acc, dark ? 0.55f : 0.45f);
    p->brk = cui_alpha(fg, dark ? 0.10f : 0.06f);
    p->brk_edge = cui_alpha(CUI_C(ui, TEXT_MUTED), 0.55f);
    p->caret = ui->accent == CUI_ACCENT_NEUTRAL ? fg : CUI_C(ui, ACCENT);
    p->muted = CUI_C(ui, TEXT_MUTED);
    if (f->o->eol_hint && f->o->eol_hint[0] && f->o->eol_hint_line > 0 && !f->g_on) {   /* the note after a line, copied */
        p->eol_n = (int)strcspn(f->o->eol_hint, "\r\n");
        p->eol = cui__frame_strdup(ui, f->o->eol_hint, p->eol_n);
        p->eol_line = f->o->eol_hint_line - 1;
    }
    if (f->g_on) {   /* the ghost text, copied: the caller owns it */
        p->g_text = cui__frame_strdup(ui, f->o->ghost, f->g_len);
        p->g_len = f->g_len; p->g_n = f->g_n; p->g_row = f->g_row; p->g_cols = f->g_cols;
    }
    p->line = CUI_C(ui, BORDER);
    p->bar = ui->accent == CUI_ACCENT_NEUTRAL ? fg : CUI_C(ui, ACCENT);
    /* the scrollbars show while scrolling, while hovered or held */
    bool recent = st->last_activity > 0 && ui->time - st->last_activity < 0.9;
    bool vb = f->over_vbar && (f->lr.hovered || st->bar_drag == 1), hb = f->over_hbar && (f->lr.hovered || st->bar_drag == 2);
    bool show_bar = recent || vb || hb || st->bar_drag || (f->lr.hovered && (f->max_sy > 0 || f->max_sx > 0));
    if (recent) cui__wakeup_after(ui, (float)(0.9 - (ui->time - st->last_activity)) + 0.01f);
    cui__tween(ui, &st->bar_t, show_bar ? 1.0f : 0.0f, show_bar ? 0.12f : 0.3f);
    p->bar_t = st->bar_t;
    p->bar_big = (vb || st->bar_drag == 1) ? 1 : (hb || st->bar_drag == 2) ? 2 : 0;
    if (st->fold) { p->fold_w = CUI__FOLD_W; p->fp = cui__edf_fold_paint(f, p, dark); }
    bdn->paint = cui__paint_editor;
    bdn->paint_data = p;
}

static cui_code_editor_result cui__code_editor_ex_body(cui_ctx *ui, const char *id_str, char *buf, size_t cap, const cui_code_editor_opts *o) {
    cui_code_editor_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_code_editor_result res;
    memset(&res, 0, sizeof res);
    res.bracket = res.bracket_match = -1;
    static char empty[1];
    if (!buf || cap == 0) { buf = empty; cap = 1; empty[0] = 0; }

    cui__edf f;
    memset(&f, 0, sizeof f);
    f.o = o; f.res = &res; f.id_str = id_str;
    f.id = cui_make_id(ui, id_str);
    f.lid = f.id ^ 0xED1B0D1u; f.sid = f.id ^ 0xED15C011u;
    cui__ed_state *st = cui_state(ui, f.id ^ CUI__ED_SALT, sizeof *st);
    cui__edit_attach(ui, f.id ^ CUI__ED_SALT, &st->ed);
    if (!st->init) {
        st->init = true;
        st->pref_col = -1;
        st->aff_pos = -1;
        cui__state_set_dtor(ui, f.id ^ CUI__ED_SALT, cui__ed_dtor);   /* the kept index, caches and history */
        if (o->autofocus) ui->focus = f.lid;
    }
    cui_push_id(ui, id_str);
    f.fid = cui_make_id(ui, "find");
    f.rid = cui_make_id(ui, "replace");
    f.gid = cui_make_id(ui, "goto");
    cui_pop_id(ui);

    cui__ed E;
    memset(&E, 0, sizeof E);
    cui__ed_ck ck = { NULL, 0, 0 };
    E.ui = ui; E.st = st; E.ck = &ck;
    if (o->doc) {   /* a document: take the edits made since last frame (by other editors or the app) */
        E.doc = o->doc;
        st->sp_on = false; st->sp_n = 0;   /* splices are for buffers */
        if (st->hist.n) { for (int i = 0; i < st->hist.n; i++) cui__ed_rec_free(ui, &st->hist.r[i]); st->hist.n = st->hist.pos = 0; st->hist.bytes = 0; }
        if (st->wc && st->wc->ok) { E.wrap = true; E.wcols = st->wc->key / 32; E.tab = st->wc->key % 32; }   /* as last frame, to count the lines an edit touched */
        cui__ed_doc_sync(&E, false);
        if (st->rjob) cui__ed_rjob_take(&E, o->read_only);   /* Replace all, done on another thread: applied now, before the frame lays out the text */
        E.wrap = false; E.wcols = 0;
    } else {
        if (st->doc) { st->doc = NULL; st->ix.ok = false; cui__ed_job_drop(&st->rjob); cui__ed_job_drop(&st->cjob); cui__ed_job_drop(&st->fjob); }   /* was on a document: everything is made again */
        E.buf = buf; E.cap = cap;
        cui__ed_take_splice(ui, st, buf, cap, o->revision);
        E.len = cui__ed_text_sync(ui, st, buf, cap, o->revision);
        E.ls = st->ix.ls; E.nl = st->ix.nl; E.maxlen = st->ix.maxlen;
    }
    E.tab = o->tab_size > 0 ? CUI_MIN(o->tab_size, 16) : 4;
    E.use_tabs = o->use_tabs;
    E.ro = o->read_only;
    f.E = &E;
    cui_edit_state *e = &st->ed;
    e->cursor = CUI_CLAMP(e->cursor, 0, E.len);
    e->anchor = CUI_CLAMP(e->anchor, 0, E.len);
    st->drag_a = CUI_CLAMP(st->drag_a, 0, E.len);   /* the text may change during a drag */
    st->drag_b = CUI_CLAMP(st->drag_b, 0, E.len);
    if (st->fjob) cui__ed_fjob_step(&E);   /* the find bar's search on another thread: its match, selected before the keys */
    const char *lang = o->plain ? "text" : o->lang;   /* plain: no colors, whatever the language */
    f.lang_kind = cui__ed_lang_kind(lang);
    bool json = lang && !strcmp(lang, "json");
    cui__lang L = cui__lang_for(json ? NULL : lang);
    if (!L.multi && !L.block_comments) cui__ed_mc_free(ui, st);

    f.size = cui__fs(ui, o->size > 0 ? o->size : 13);
    f.lh = roundf(f.size * 1.6f);
    st->lh_seen = f.lh;
    f.cw = cui__text_width(ui, CUI_FONT_MONO, f.size, "0000000000000000", 16, true) / 16.0f;
    int digits = 2;
    for (int v = E.nl / 100; v > 0; v /= 10) digits++;
    f.gutter = o->no_line_numbers ? CUI__ED_GAP : 12 + (float)digits * f.cw + 14;
    if (o->glyph_lane) f.gutter += CUI__ED_LANE + (o->no_line_numbers ? CUI__ED_LANE_X : 0);
    if (o->folding) f.gutter += CUI__FOLD_W;   /* the fold markers' lane */
    f.lane_hover = -1;
    f.height = o->height > 0 ? o->height : 320;

    f.br = cui__prev_rect(ui, f.lid);
    f.known = cui__has_prev_rect(ui, f.lid) && f.br.w > 0;
    if (!f.known) { ui->animating = true; f.br.w = 480; f.br.h = f.height - 2 - (st->mode ? 41 : 0); }
    f.code_w = CUI_MAX(1.0f, f.br.w - f.gutter - CUI__ED_GAP);
    f.view_h = CUI_MAX((double)f.lh, (double)f.br.h - 2 * CUI__ED_INSET);
    if (o->wrap) {
        E.wrap = true;
        E.wcols = CUI_MAX(8, (int)floorf((f.code_w - CUI__ED_BAR) / f.cw));   /* the bar's zone stays free of text */
        cui__ed_wrap_sync(&E);
    } else cui__ed_wc_free(ui, st);
    if (o->folding || o->minimap || st->fold || st->mm) cui__edf_fold_begin(&f);
    f.content_h = (double)cui__ed_rows(&E) * f.lh;
    f.max_sy = CUI_MAX(0.0, f.content_h - f.view_h);

    cui__edf_requests(&f);   /* after the wrap width is known: an edit from code patches the wrap counts too */
    cui__edm_frame(&f);      /* `.multi_cursor`: its state, the selections added from code */
    if (o->ghost) {   /* the ghost's rows, for the pointer: as they were drawn */
        cui__edf_ghost(&f);
        f.content_h += (double)f.g_n * f.lh;
        f.max_sy = CUI_MAX(0.0, f.content_h - f.view_h);
        f.g_cn = f.g_n;
    }

    /* input */
    f.mods = ui->mods;
    f.shift = (f.mods & CUI_MOD_SHIFT) != 0; f.prim = (f.mods & CUI_MOD_PRIMARY) != 0;
    cui__keys_held held;
    bool hold = o->edit_menu && cui__edit_menu_hold(ui, f.id ^ 0xED17E3u, &held);   /* its own menu showing has the keys */
    cui__edf_bar_keys(&f);
    cui__edf_pointer(&f);
    bool em_press = res.context_clicked, em_open = false;   /* a right press: the edit menu is for this editor */
    if (em_press && !res.context_gutter && o->edit_menu) {   /* CUI's own menu: the caret goes to the click, unless inside the selection */
        int s0 = CUI_MIN(e->cursor, e->anchor), s1 = CUI_MAX(e->cursor, e->anchor), at = res.context_offset;
        if (at >= 0 && (s0 == s1 || at < s0 || at > s1)) { e->cursor = e->anchor = at; st->pref_col = -1; }
        ui->focus = f.lid;
        res.context_clicked = false;
        res.context_line = 0; res.context_offset = 0; res.context_x = res.context_y = 0;
        em_open = true;
    }
    if (st->mm) cui__edf_mm_input(&f);
    f.focused = ui->focus == f.lid;
    if (!f.focused) st->tab_free = false;
    if (f.focused) cui__edf_keys(&f);
    if (hold) cui__edit_menu_release(ui, &held);

    /* build */
    bool dark = ui->mode == CUI_THEME_DARK;
    int outer = cui__node_new(ui, f.id);
    cui_node *on = &ui->nodes[outer];
    on->w = o->width.kind ? o->width : CUI_FILL;
    on->h = o->height < 0 ? CUI_FILL : CUI_PX(f.height);
    on->min_h = 80;
    on->radius = CUI_CORNERS(o->borderless ? 0 : ui->theme.radius_control);
    cui_color bg = o->borderless ? CUI_C(ui, BACKGROUND)
                 : dark ? cui_mix(CUI_C(ui, SURFACE), CUI_C(ui, BACKGROUND), 0.4f) : CUI_C(ui, SURFACE_MUTED);
    on->bg = bg;   /* the code block's surface */
    on->border = o->borderless ? 0 : 1;
    cui__tween(ui, &st->focus_t, (ui->focus == f.lid || ui->focus == f.fid || ui->focus == f.rid || ui->focus == f.gid) ? 1.0f : 0.0f, CUI__T_FOCUS);
    on->border_color = cui_mix(CUI_C(ui, BORDER), cui__edge_on(ui), st->focus_t * 0.7f);
    on->flags |= CUI_NF_CLIP;
    cui__open(ui, outer);
    if (st->mode) cui__edf_build_bar(&f);
    if (st->fold) cui__edf_fold_reveal(&f);
    if (o->ghost) cui__edf_ghost(&f);   /* after the keys: what this frame draws */
    cui__edf_follow_caret(&f);
    if (st->mm) cui__edf_mm_open(&f);
    cui__edf_build_lines(&f, &L, json, dark);
    if (st->mm) cui__edf_mm_build(&f, &L, json, dark);
    if (f.focused) cui__caret_wakeup(ui);
    {
        cui_rect cr = { f.gx + CUI__ED_GAP + (float)((double)f.caret_vcol * f.cw - st->sx),
                        f.br.y + CUI__ED_INSET + (float)((double)f.caret_row * f.lh - st->sy), 1, f.lh };
        if (f.focused && ui->platform.set_text_input_rect) { ui->text_input_secret = false; ui->platform.set_text_input_rect(ui->platform.user, cr); }
        res.caret_x = cr.x;
        res.caret_y = cr.y;
        res.caret_h = cr.h;
    }
    if (f.focused && !o->borderless) cui__focus_ring(ui, outer, ui->focus_visible ? 1.0f : 0.0f);
    cui__close(ui);   /* outer */
    ui->last_id = f.id;

    if (E.changed && !o->revision && !E.doc) st->ix.hash = cui__ed_hash_text(buf, (size_t)E.len);   /* next frame: the text is as the editor left it */
    res.changed = E.changed;
    res.splice_start = E.rep_on ? E.rep_a : -1;
    res.splice_removed = E.rep_on ? E.rep_b0 - E.rep_a : 0;
    res.splice_inserted = E.rep_on ? E.rep_b1 - E.rep_a : 0;
    res.refused = E.refused;
    if (st->cjob && st->mode != 1) cui__ed_job_drop(&st->cjob);   /* the bar closed: its count is not wanted */
    if (st->fjob && st->mode != 1) cui__ed_job_drop(&st->fjob);   /* nor its search */
    res.working = st->sjob || st->rjob || st->cjob || st->fjob;
    res.bar_open = st->mode != 0;
    res.focused = ui->focus == f.lid || ui->focus == f.fid || ui->focus == f.rid || ui->focus == f.gid;
    res.cursor = e->cursor; res.anchor = e->anchor;
    res.line = f.caret_line + 1; res.column = f.caret_col + 1;
    res.line_count = E.nl;
    res.length = E.len;
    res.cursor_count = 1 + cui__edm_count(st);
    res.fold_count = st->fold ? st->fold->n : 0;
    res.hidden_lines = st->fold ? st->fold->hidden : 0;
    bool can_undo = E.doc ? cui_text_doc_can_undo(E.doc) : st->hist.pos > 0;
    bool can_redo = E.doc ? cui_text_doc_can_redo(E.doc) : st->hist.pos < st->hist.n;
    cui__edit_seen(ui, f.lid, (E.ro ? CUI__EM_RO : 0) | (e->cursor != e->anchor ? CUI__EM_SEL : 0) | (can_undo ? CUI__EM_UNDO : 0) |
                              (can_redo ? CUI__EM_REDO : 0), ui->focus == f.lid, em_press);
    cui__edit_menu_popup(ui, f.id ^ 0xED17E3u, em_open, o->keys);   /* .edit_menu: nothing unless it was opened */
    ui->last_id = f.id;
    return res;
}

#include "cui_editor_multi.h"   /* multiple cursors and column selection: uses the functions above */
