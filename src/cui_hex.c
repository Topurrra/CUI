/* Hex viewer: offsets, bytes in hex and as ASCII, for binary tools. The view
 * scrolls by itself, in rows kept as a double, so only the rows in sight are
 * built and very large buffers stay exact. */
#include "cui_internal.h"


#define CUI__HEX_SALT  0x4E3A11u
#define CUI__HEX_BAR   12.0f            /* scrollbar zone along the right edge */
#define CUI__HEX_INSET 4.0f             /* above the first row and below the last */
#define CUI__HEX_COPY_MAX ((size_t)1 << 22)   /* bytes copied at most (4 MiB) */

typedef struct {
    float wheel_v;
    double pos, target;                 /* top of the view, in rows */
    cui_hex_selection own;              /* the selection when the caller passes none */
    size_t goto_off;
    size_t nibble_at;                   /* the byte whose high digit was typed */
    double last_activity;               /* wheel or drag, shows the scrollbar */
    float bar_t, bar_grab;
    cui_id tip;                         /* tooltip anchor last asked for */
    bool goto_pending, dragging, bar_drag, nibble;
    bool text_col, own_insert;          /* .on_edit: the keys type into the text column; insert mode without .insert */
} cui__hex_state;

typedef struct {
    int bpr, digits;
    bool ascii;
    float cw, pad, x_off, x_hex, gg, x_ascii, need;
} cui__hex_geom;

static float cui__hex_cell_x(const cui__hex_geom *g, int i) { return g->x_hex + (float)i * 3.0f * g->cw + (float)(i / 8) * g->gg; }
static float cui__hex_hex_end(const cui__hex_geom *g) { return cui__hex_cell_x(g, g->bpr - 1) + 2.0f * g->cw; }

static cui__hex_geom cui__hex_make(float cw, int digits, int bpr, bool ascii, bool tight) {
    cui__hex_geom g;
    memset(&g, 0, sizeof g);
    g.bpr = bpr; g.digits = digits; g.ascii = ascii; g.cw = cw;
    g.pad = tight ? 8 : 12;
    g.gg = cw;                          /* the small gap after every 8 bytes */
    g.x_off = g.pad;
    g.x_hex = g.pad + (float)digits * cw + (tight ? 1.5f : 2.0f) * cw;
    float end = cui__hex_hex_end(&g);
    g.x_ascii = end + 2.0f * cw;
    g.need = (ascii ? g.x_ascii + (float)bpr * cw : end) + g.pad;
    return g;
}

/* The widest layout that fits w: fewer bytes per row first (down to 8), then
 * no ASCII column, then tighter margins, then 4 bytes per row. */
static cui__hex_geom cui__hex_fit(float cw, int digits, int bpr, bool ascii, float w) {
    bool ladder = bpr < 0;                /* 24, 48, 64 and "fit" (negative here) step down 64, 48, 32, 24, 16, 8; 8, 16, 32 halve as ever */
    if (ladder) bpr = -bpr;
    cui__hex_geom g = cui__hex_make(cw, digits, bpr, ascii, false);
    if (w <= 0) return g;
    while (g.need > w && bpr > 8) {
        if (ladder) bpr = bpr > 48 ? 48 : bpr > 32 ? 32 : bpr > 24 ? 24 : bpr > 16 ? 16 : 8;
        else bpr /= 2;
        g = cui__hex_make(cw, digits, bpr, ascii, false);
    }
    if (g.need <= w) return g;
    if (ascii) { g = cui__hex_make(cw, digits, 8, false, false); if (g.need <= w) return g; }
    g = cui__hex_make(cw, digits, 8, false, true);
    if (g.need <= w) return g;
    return cui__hex_make(cw, digits, 4, false, true);
}

static void cui__hex_digits(char *out, uint64_t v, int n) {
    static const char hx[] = "0123456789ABCDEF";
    for (int i = n - 1; i >= 0; i--) { out[i] = hx[v & 15u]; v >>= 4; }
    out[n] = 0;
}

static bool cui__hex_printable(uint8_t c) { return c >= 0x20 && c < 0x7F; }

/* anchor: the fixed end of the selection (the cursor is the moving end) */
static size_t cui__hex_anchor(const cui_hex_selection *s) {
    if (s->length == 0) return s->cursor;
    size_t last = s->start + s->length - 1;
    return s->cursor == s->start && s->length > 1 ? last : s->start;
}
static void cui__hex_select(cui_hex_selection *s, size_t anchor, size_t cursor) {
    s->start = CUI_MIN(anchor, cursor);
    s->length = CUI_MAX(anchor, cursor) - s->start + 1;
    s->cursor = cursor;
}

/* Byte at x (relative to the view) in row `row`. With clamp, a point beside
 * the columns or past the end picks the nearest byte; otherwise -1. */
static int64_t cui__hex_hit(const cui__hex_geom *g, float x, size_t row, size_t size, bool clamp) {
    int col = -1;
    float cw = g->cw, hex_end = cui__hex_hex_end(g);
    if (x >= g->x_hex - cw * 0.5f && x < hex_end + cw * 0.5f) {
        for (col = 0; col < g->bpr - 1; col++) {
            float next = cui__hex_cell_x(g, col + 1);
            if (x < (cui__hex_cell_x(g, col) + 2.0f * cw + next) * 0.5f) break;
        }
    } else if (g->ascii && x >= g->x_ascii - cw * 0.5f && x < g->x_ascii + (float)g->bpr * cw + cw * 0.5f) {
        col = (int)floorf((x - g->x_ascii) / cw);
        col = CUI_CLAMP(col, 0, g->bpr - 1);
    } else if (clamp) {
        if (x < g->x_hex) col = 0;
        else if (g->ascii && x >= (hex_end + g->x_ascii) * 0.5f && x < g->x_ascii) col = 0;
        else col = g->bpr - 1;
        if (g->ascii && x >= g->x_ascii + (float)g->bpr * cw) col = g->bpr - 1;
    }
    if (col < 0) return -1;
    size_t bpr = (size_t)g->bpr;
    if (row > (SIZE_MAX - (size_t)col) / bpr) return clamp && size ? (int64_t)(size - 1) : -1;
    size_t b = row * bpr + (size_t)col;
    if (b >= size) return clamp && size ? (int64_t)(size - 1) : -1;
    return (int64_t)b;
}

/* bytes [off, off + n) into dst, from the caller's memory or its .read; how many */
static size_t cui__hex_fetch(const cui_hex_view_opts *o, const uint8_t *bytes, size_t off, uint8_t *dst, size_t n) {
    if (!o->read) { memcpy(dst, bytes + off, n); return n; }
    size_t got = o->read(o->user, off, dst, n);
    if (got < n) memset(dst + got, 0, n - got);
    return got;
}

static void cui__hex_copy(cui_ctx *ui, const cui_hex_view_opts *o, const uint8_t *bytes, size_t start, size_t len, bool ascii) {
    if (!ui->platform.set_clipboard || len == 0) return;
    if (len > CUI__HEX_COPY_MAX) len = CUI__HEX_COPY_MAX;
    size_t cap = ascii ? len + 1 : len * 3;
    char *out = cui__alloc(ui, cap);
    uint8_t *tmp = o->read ? cui__alloc(ui, len) : NULL;   /* read through .read once, then formatted */
    if (!out || (o->read && !tmp)) { cui__free(ui, out); cui__free(ui, tmp); return; }
    if (tmp) { cui__hex_fetch(o, NULL, start, tmp, len); bytes = tmp; start = 0; }
    static const char hx[] = "0123456789ABCDEF";
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = bytes[start + i];
        if (ascii) out[n++] = cui__hex_printable(c) ? (char)c : '.';
        else {
            if (i) out[n++] = ' ';
            out[n++] = hx[c >> 4];
            out[n++] = hx[c & 15];
        }
    }
    out[n] = 0;
    ui->platform.set_clipboard(ui->platform.user, out);
    cui__free(ui, out);
    cui__free(ui, tmp);
}

/* ---- painting ---- */

typedef struct { size_t a, b; cui_color tint, text; } cui__hex_mark;   /* bytes [a, b) */

typedef struct {
    cui__hex_geom g;
    int bpr_req;
    bool ascii_req;
    cui_id sid;
    float size, row_h, header_h, bar_t;
    double pos, max_top, view_rows;
    size_t size_bytes, first_row, row_count;   /* rows [first_row, first_row + row_count) */
    const uint8_t *bytes;                      /* a copy of those rows */
    uint64_t base;
    bool header, empty, has_sel, bar_big, show_cursor, nibble;
    bool editing, text_col, insert;            /* .on_edit: the column typed into is marked, insert mode is a bar */
    size_t sel_lo, sel_hi, cursor;
    int64_t hover;
    const cui__hex_mark *marks; int nmarks;
    cui_color fg, muted, secondary, sel, hover_c, bar, line;
} cui__hex_paint;

/* one tinted run per row: bytes a..b (columns) in both columns */
static void cui__hex_run(cui_ctx *ui, const cui__hex_paint *p, cui_rect r, float y, int a, int b, cui_color c) {
    const cui__hex_geom *g = &p->g;
    float h = p->row_h - 2;
    float x0 = cui__hex_cell_x(g, a) - g->cw * 0.4f, x1 = cui__hex_cell_x(g, b) + 2.0f * g->cw + g->cw * 0.4f;
    cui_draw_rect(ui, (cui_rect){ r.x + x0, y + 1, x1 - x0, h }, CUI_CORNERS(4), c);
    if (g->ascii) {
        float a0 = g->x_ascii + (float)a * g->cw - 1, a1 = g->x_ascii + (float)(b + 1) * g->cw + 1;
        cui_draw_rect(ui, (cui_rect){ r.x + a0, y + 1, a1 - a0, h }, CUI_CORNERS(4), c);
    }
}

static void cui__hex_cell_rects(const cui__hex_paint *p, cui_rect r, float y, int col, cui_rect *hex, cui_rect *asc) {
    const cui__hex_geom *g = &p->g;
    *hex = (cui_rect){ r.x + cui__hex_cell_x(g, col) - 3, y + 1, 2.0f * g->cw + 6, p->row_h - 2 };
    *asc = (cui_rect){ r.x + g->x_ascii + (float)col * g->cw - 1, y + 1, g->cw + 2, p->row_h - 2 };
}

/* an editing view's cursor: a box in the column typed into and a quieter one in the other; in insert mode a bar
 * before the byte instead */
static void cui__hex_edit_cursor(cui_ctx *ui, const cui__hex_paint *p, cui_rect r, float y, int col) {
    const cui__hex_geom *g = &p->g;
    cui_rect hr, ar;
    cui__hex_cell_rects(p, r, y, col, &hr, &ar);
    cui_color on = p->bar, off = cui_alpha(p->bar, 0.45f);
    cui_color hc = p->text_col ? off : on, ac = p->text_col ? on : off;
    if (p->insert) {
        cui_draw_rect(ui, (cui_rect){ hr.x, hr.y + 1, 2, hr.h - 2 }, CUI_CORNERS(1), hc);
        if (g->ascii) cui_draw_rect(ui, (cui_rect){ ar.x - 1, ar.y + 1, 2, ar.h - 2 }, CUI_CORNERS(1), ac);
    } else {
        cui_draw_rect_border(ui, hr, CUI_CORNERS(4), CUI_TRANSPARENT, hc, p->text_col ? 1.0f : 1.5f);
        if (g->ascii) cui_draw_rect_border(ui, ar, CUI_CORNERS(3), CUI_TRANSPARENT, ac, p->text_col ? 1.5f : 1.0f);
    }
    if (p->nibble)   /* the high digit is typed: a block over the low one, which is next */
        cui_draw_rect(ui, (cui_rect){ r.x + cui__hex_cell_x(g, col) + g->cw, y + 4, g->cw, p->row_h - 8 }, CUI_CORNERS(2), cui_alpha(p->bar, 0.28f));
}

static void cui__paint_hex(cui_ctx *ui, cui_node *n, void *data) {
    cui__hex_paint *p = data;
    cui_rect r = n->rect;
    const cui__hex_geom *g = &p->g;
    /* the wheel comes here while the pointer is over the view and it can scroll */
    {
        cui_rect clip = ui->dl.clip_stack[ui->dl.clip_depth - 1];
        float s = ui->scale;
        cui_rect cp = { clip.x / s, clip.y / s, clip.w / s, clip.h / s };
        cui_scroll_state *ss = cui_state(ui, p->sid, sizeof *ss);
        ss->view_w = r.w; ss->view_h = r.h;
        ss->content_w = r.w;
        ss->content_h = p->max_top > 0 ? r.h + 1e6f : r.h;
        cui__paint_add_hit(ui, p->sid, cui__rect_intersect(r, cp), CUI_NF_SCROLL_Y);
    }
    if (p->empty) {
        const char *msg = "No data";
        float fs = cui__fs(ui, ui->theme.text_body);
        float w = cui__text_width(ui, CUI_FONT_BODY, fs, msg, -1, false);
        float fh = cui__font_line_height(ui, CUI_FONT_BODY, fs);
        cui__draw_text_line(ui, CUI_FONT_BODY, fs, r.x + (r.w - w) * 0.5f, r.y + (r.h - fh) * 0.5f, p->muted, msg, -1, false);
        return;
    }
    /* laid out for last frame's width; ask again when this one needs another layout */
    cui__hex_geom now = cui__hex_fit(g->cw, g->digits, p->bpr_req, p->ascii_req, r.w);
    if (now.bpr != g->bpr || now.ascii != g->ascii) cui_request_redraw(ui);
    float size = p->size, cw = g->cw;
    float fh = cui__font_line_height(ui, CUI_FONT_MONO, size);
    float ty = (p->row_h - fh) * 0.5f;
    int hover_col = p->hover >= 0 ? (int)((size_t)p->hover % (size_t)g->bpr) : -1;
    size_t hover_row = p->hover >= 0 ? (size_t)p->hover / (size_t)g->bpr : SIZE_MAX;
    char buf[24];
    if (p->header) {
        for (int i = 0; i < g->bpr; i++) {
            cui__hex_digits(buf, (uint64_t)i, 2);
            cui_color c = i == hover_col ? p->secondary : p->muted;
            cui__draw_text_line(ui, CUI_FONT_MONO, size, r.x + cui__hex_cell_x(g, i), r.y + ty, c, buf, 2, true);
            if (g->ascii) {
                cui__hex_digits(buf, (uint64_t)i, 1);
                cui__draw_text_line(ui, CUI_FONT_MONO, size, r.x + g->x_ascii + (float)i * cw, r.y + ty, c, buf, 1, true);
            }
        }
        cui_draw_rect(ui, (cui_rect){ r.x, r.y + p->header_h - 1, r.w, 1 }, CUI_CORNERS(0), p->line);
    }
    cui_rect area = { r.x, r.y + p->header_h, r.w, r.h - p->header_h };
    cui_push_clip(ui, area);
    for (size_t k = 0; k < p->row_count; k++) {
        size_t row = p->first_row + k;
        size_t b0 = row * (size_t)g->bpr;
        int ncols = b0 < p->size_bytes ? (int)CUI_MIN((size_t)g->bpr, p->size_bytes - b0) : 0;   /* 0: the row of the cell after the end */
        float y = area.y + CUI__HEX_INSET + (float)((double)row - p->pos) * p->row_h;
        size_t b1 = b0 + (size_t)ncols - 1;
        /* highlighted ranges, then the selection over them */
        for (int m = 0; ncols > 0 && m < p->nmarks; m++) {
            const cui__hex_mark *mk = &p->marks[m];
            if (mk->b <= b0 || mk->a > b1) continue;
            int a = (int)(CUI_MAX(mk->a, b0) - b0), b = (int)(CUI_MIN(mk->b - 1, b1) - b0);
            cui__hex_run(ui, p, r, y, a, b, mk->tint);
        }
        if (ncols > 0 && p->has_sel && p->sel_hi >= b0 && p->sel_lo <= b1) {
            int a = (int)(CUI_MAX(p->sel_lo, b0) - b0), b = (int)(CUI_MIN(p->sel_hi, b1) - b0);
            cui__hex_run(ui, p, r, y, a, b, p->sel);
        }
        cui_rect hr, ar;
        if (row == hover_row) {
            cui__hex_cell_rects(p, r, y, hover_col, &hr, &ar);
            cui_draw_rect(ui, hr, CUI_CORNERS(4), p->hover_c);
            if (g->ascii) cui_draw_rect(ui, ar, CUI_CORNERS(3), p->hover_c);
        }
        bool cur_here = p->show_cursor && p->cursor >= b0 && p->cursor - b0 < (size_t)g->bpr;
        if (cur_here && p->editing) cui__hex_edit_cursor(ui, p, r, y, (int)(p->cursor - b0));
        else if (cur_here) {
            int col = (int)(p->cursor - b0);
            cui__hex_cell_rects(p, r, y, col, &hr, &ar);
            cui_draw_rect_border(ui, hr, CUI_CORNERS(4), CUI_TRANSPARENT, p->bar, 1.5f);
            if (g->ascii) cui_draw_rect_border(ui, ar, CUI_CORNERS(3), CUI_TRANSPARENT, p->bar, 1.5f);
            if (p->nibble)   /* the high digit is typed: a block over the low one, which is next */
                cui_draw_rect(ui, (cui_rect){ r.x + cui__hex_cell_x(g, col) + cw, y + 4, cw, p->row_h - 8 }, CUI_CORNERS(2), cui_alpha(p->bar, 0.28f));
        }
        /* text */
        cui__hex_digits(buf, p->base + (uint64_t)b0, g->digits);
        bool here = row == hover_row || cur_here;
        cui__draw_text_line(ui, CUI_FONT_MONO, size, r.x + g->x_off, y + ty, here ? p->secondary : p->muted, buf, g->digits, true);
        const uint8_t *src = p->bytes + k * (size_t)g->bpr;
        for (int i = 0; i < ncols; i++) {
            uint8_t c = src[i];
            size_t at = b0 + (size_t)i;
            cui_color tc = p->fg;
            for (int m = p->nmarks - 1; m >= 0; m--)
                if (at >= p->marks[m].a && at < p->marks[m].b) { tc = p->marks[m].text; break; }
            /* zero bytes and dots step back, less so on a selection or under the pointer */
            cui_color quiet = p->muted;
            if ((p->has_sel && at >= p->sel_lo && at <= p->sel_hi) || (int64_t)at == p->hover) { tc = p->fg; quiet = p->secondary; }
            cui__hex_digits(buf, c, 2);
            cui__draw_text_line(ui, CUI_FONT_MONO, size, r.x + cui__hex_cell_x(g, i), y + ty, c ? tc : quiet, buf, 2, true);
            if (g->ascii) {
                bool pr = cui__hex_printable(c);
                buf[0] = pr ? (char)c : '.';
                cui__draw_text_line(ui, CUI_FONT_MONO, size, r.x + g->x_ascii + (float)i * cw, y + ty, pr ? tc : quiet, buf, 1, true);
            }
        }
    }
    cui_pop_clip(ui);
    if (p->max_top > 0 && p->bar_t > 0.01f) {
        float track_h = area.h - 6;
        double total = p->view_rows + p->max_top;
        float thumb_h = CUI_MAX(28.0f, track_h * (float)(p->view_rows / total));
        float y = area.y + 3 + (float)(p->pos / p->max_top) * (track_h - thumb_h);
        float w = p->bar_big ? 8 : 6;
        cui_color c = cui_alpha(p->bar, (p->bar_big ? 0.38f : 0.26f) * p->bar_t);
        cui_draw_rect(ui, (cui_rect){ r.x + r.w - w - 3, y, w, thumb_h }, CUI_CORNERS(w * 0.5f), c);
    }
}

/* ---- the view ---- */

void cui_hex_view_goto(cui_ctx *ui, const char *id_str, size_t offset) {
    cui__hex_state *s = cui_state(ui, cui_make_id(ui, id_str) ^ CUI__HEX_SALT, sizeof *s);
    s->goto_pending = true;
    s->goto_off = offset;
    ui->animating = true;
}

bool cui_hex_view_focused(cui_ctx *ui, const char *id_str) { return ui->focus && ui->focus == (cui_make_id(ui, id_str) ^ 0x4E5B0D1u); }
void cui_hex_view_focus(cui_ctx *ui, const char *id_str) { cui_focus_set(ui, cui_make_id(ui, id_str) ^ 0x4E5B0D1u, true); }

static int cui__hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static cui_hex_result cui__hex_view_ex_body(cui_ctx *ui, const char *id_str, const uint8_t *data, size_t size, cui_hex_selection *sel, const cui_hex_view_opts *o);

/* left to right in any interface: see cui__keep_ltr */
cui_hex_result cui_hex_view_ex(cui_ctx *ui, const char *id_str, const uint8_t *data, size_t size, cui_hex_selection *sel, const cui_hex_view_opts *o) {
    int first = ui->node_count;
    cui_hex_result r = cui__hex_view_ex_body(ui, id_str, data, size, sel, o);
    cui__keep_ltr(ui, first);
    return r;
}

/* one frame of the hex view: what its phases share */
typedef struct {
    cui_ctx *ui;
    const cui_hex_view_opts *o;
    cui_hex_result *res;
    cui_id id, lid, sid;                /* the view, its rows, its scroll */
    cui__hex_state *s;
    cui_hex_selection *sel;
    const uint8_t *bytes; size_t size;
    size_t ncur;                        /* places the cursor can be: the bytes, and with on_edit (not fixed_size) the cell after them */
    bool *insert;                       /* on_edit: insert mode (the caller's, or the state's) */
    size_t elo, ehi;                    /* bytes this frame's edits touched */
    float fsize, row_h, cw;             /* text size, row height, column width */
    int bpr_req;                        /* bytes per row asked for */
    bool header; float header_h;
    cui_rect br; bool has_rect;         /* the rows' box, last frame */
    cui__hex_geom g; size_t bpr, rows;  /* columns as they fit, bytes per row, row count */
    float height, rows_h, rows_top;
    double view_rows, max_top;          /* rows in view, and the furthest scroll */
    cui_interact lr;
    bool over_bar;                      /* the pointer is over the scrollbar's zone */
    bool center, reveal;                /* bring the cursor into view (centered after a go to) */
    bool bar_hover;
} cui__hxf;

/* a press: on the scrollbar it grabs the thumb; on a byte it selects it (Shift extends) */
static void cui__hxf_press(cui__hxf *f, float lx, double row_f) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    s->nibble = false;
    if (f->over_bar) {
        float track_h = f->rows_h - 6;
        float thumb_h = CUI_MAX(28.0f, track_h * (float)(f->view_rows / (f->view_rows + f->max_top)));
        float thumb_y = f->rows_top + 3 + (float)(s->pos / f->max_top) * (track_h - thumb_h);
        s->bar_grab = ui->my >= thumb_y && ui->my <= thumb_y + thumb_h ? ui->my - thumb_y : thumb_h * 0.5f;
        s->bar_drag = true;
    } else if (ui->my >= f->rows_top) {
        int64_t b = row_f >= 0 && row_f < (double)f->rows ? cui__hex_hit(&f->g, lx, (size_t)row_f, f->ncur, true) : -1;
        if (b >= 0) {
            size_t anchor = (ui->mods & CUI_MOD_SHIFT) ? cui__hex_anchor(f->sel) : (size_t)b;
            cui__hex_select(f->sel, anchor, (size_t)b);
            s->dragging = true;
            if (f->o->on_edit && !(ui->mods & CUI_MOD_SHIFT)) s->text_col = f->g.ascii && lx >= (cui__hex_hex_end(&f->g) + f->g.x_ascii) * 0.5f;
        } else f->sel->length = 0;
    }
}

/* dragging a selection; past the top or bottom edge the view scrolls, faster further out */
static void cui__hxf_drag_select(cui__hxf *f, float lx, double row_f) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    float top = f->rows_top, bottom = f->br.y + f->br.h;
    if (ui->my < top || ui->my > bottom) {
        float dist = ui->my < top ? top - ui->my : ui->my - bottom;
        double step = (double)ui->dt * (6.0 + 8.0 * dist / f->row_h);
        s->target = s->pos = CUI_MAX(0.0, CUI_MIN(f->max_top, s->pos + (ui->my < top ? -step : step)));
        ui->animating = true;
    }
    double lo = floor(s->pos), hi = CUI_MAX(lo, ceil(s->pos + f->view_rows) - 1);
    double rf = CUI_MAX(lo, CUI_MIN(hi, row_f));
    rf = CUI_MAX(0.0, CUI_MIN((double)f->rows - 1, rf));
    int64_t b = cui__hex_hit(&f->g, lx, (size_t)rf, f->ncur, true);
    if (b >= 0 && (size_t)b != f->sel->cursor) cui__hex_select(f->sel, cui__hex_anchor(f->sel), (size_t)b);
}

/* the pointer: press, the scrollbar, drag selection, the byte under it, the wheel */
static void cui__hxf_pointer(cui__hxf *f) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    cui_rect br = f->br;
    f->lr = cui__interact(ui, f->lid, CUI_IF_FOCUSABLE | CUI_IF_DRAG);
    f->over_bar = f->has_rect && f->max_top > 0 && ui->mx >= br.x + br.w - CUI__HEX_BAR;
    if (f->has_rect && f->ncur > 0) {
        float lx = ui->mx - br.x;
        double row_f = s->pos + (double)(ui->my - f->rows_top - CUI__HEX_INSET) / f->row_h;
        if (f->lr.hovered && ui->mpressed[0]) cui__hxf_press(f, lx, row_f);
        if (s->bar_drag && f->lr.active && ui->mdown[0]) {
            float track_h = f->rows_h - 6;
            float thumb_h = CUI_MAX(28.0f, track_h * (float)(f->view_rows / (f->view_rows + f->max_top)));
            float t = (ui->my - f->rows_top - 3 - s->bar_grab) / CUI_MAX(1.0f, track_h - thumb_h);
            s->pos = s->target = cui__clampf(t, 0, 1) * f->max_top;
            s->last_activity = ui->time;
        }
        if (s->dragging && f->lr.active && ui->mdown[0]) cui__hxf_drag_select(f, lx, row_f);
        if (f->lr.hovered && !f->lr.active && !f->over_bar && ui->my >= f->rows_top && row_f >= 0 && row_f < (double)f->rows)
            f->res->hovered = f->size ? cui__hex_hit(&f->g, lx, (size_t)row_f, f->size, false) : -1;
    }
    if (!ui->mdown[0]) s->dragging = s->bar_drag = false;
    if (ui->scroll_target == f->sid && ui->scroll_dy != 0 && f->max_top > 0) {
        double delta = -(double)ui->scroll_dy * 3.0;
        if (ui->smooth_motion) {
            bool direct = ui->precise_wheel || ui->autoscroll.active;
            if (direct || (s->target - s->pos) * delta < 0) { s->target = s->pos; s->wheel_v = 0; }
            if (direct) s->pos = CUI_CLAMP(s->pos + delta, 0.0, f->max_top);
        }
        s->target += delta;
        s->last_activity = ui->time;
        ui->scroll_dy = 0;   /* consumed */
    }
}

/* typing hex digits overwrites the byte at the cursor, high nibble first */
static void cui__hxf_type(cui__hxf *f, size_t last) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    cui_hex_selection *sel = f->sel;
    bool used = false;
    size_t lo = SIZE_MAX, hi = 0;
    if (s->nibble && s->nibble_at != sel->cursor) s->nibble = false;
    for (int i = 0; i < ui->text_in_len; i++) {
        int v = cui__hex_value(ui->text_in[i]);
        if (v < 0) continue;
        used = true;
        size_t at = sel->cursor;
        uint8_t *p = &f->o->edit[at];
        if (!s->nibble) {
            *p = (uint8_t)((v << 4) | (*p & 0x0F));
            s->nibble = true;
            s->nibble_at = at;
        } else {
            *p = (uint8_t)((*p & 0xF0) | v);
            s->nibble = false;
            if (at < last) sel->cursor = at + 1;
        }
        lo = CUI_MIN(lo, at); hi = CUI_MAX(hi, at);
        cui__hex_select(sel, sel->cursor, sel->cursor);
    }
    if (used) {
        f->res->edited = true;
        f->res->edit_offset = lo;
        f->res->edit_length = hi - lo + 1;
        ui->text_in_len = 0;
        ui->text_in[0] = 0;
        ui->focus_visible = true;   /* typing is keyboard use: show the cursor */
        f->reveal = true;
    }
}

/* ---- editing through .on_edit ---- */

/* what follows the size: the cursor's places, rows and the scroll range (again after an edit changed it) */
static void cui__hxf_size(cui__hxf *f) {
    const cui_hex_view_opts *o = f->o;
    f->ncur = f->size + (o->on_edit && !o->fixed_size ? 1 : 0);
    f->rows = f->ncur ? (f->ncur - 1) / f->bpr + 1 : 0;
    float content_h = (float)f->rows * f->row_h + 2 * CUI__HEX_INSET;
    f->height = o->height > 0 ? o->height : CUI_MIN(320.0f, f->header_h + (f->ncur ? content_h : 96.0f) + 2);
    f->rows_h = (f->has_rect ? f->br.h : f->height - 2) - f->header_h;
    f->view_rows = CUI_MAX(1.0, (double)(f->rows_h - 2 * CUI__HEX_INSET) / f->row_h);
    f->max_top = CUI_MAX(0.0, (double)f->rows - f->view_rows);
}

/* the selection kept to the bytes (the cell after the end is a place, not a byte) */
static void cui__hxf_clamp_sel(cui__hxf *f) {
    cui_hex_selection *sel = f->sel;
    if (f->ncur == 0) { memset(sel, 0, sizeof *sel); return; }
    if (sel->cursor >= f->ncur) sel->cursor = f->ncur - 1;
    if (sel->start >= f->size) sel->length = 0;
    else if (sel->length > f->size - sel->start) sel->length = f->size - sel->start;
}

static void cui__hxf_put_cursor(cui__hxf *f, size_t at) {
    f->sel->start = f->sel->cursor = at;
    f->sel->length = 1;
    cui__hxf_clamp_sel(f);
}

static void cui__hxf_apply(cui__hxf *f, cui_hex_edit_kind kind, size_t off, const uint8_t *bytes, size_t n, bool merge) {
    if (n == 0) return;
    cui_hex_edit e = { kind, off, n, kind == CUI_HEX_EDIT_DELETE ? NULL : bytes, merge };
    f->size = f->o->on_edit(f->o->user, &e);
    f->elo = CUI_MIN(f->elo, off);
    f->ehi = CUI_MAX(f->ehi, off + n);
    f->res->edited = true;
    cui__hxf_size(f);
}

static void cui__hxf_delete_sel(cui__hxf *f) {
    size_t a = f->sel->start;
    cui__hxf_apply(f, CUI_HEX_EDIT_DELETE, a, NULL, f->sel->length, false);
    cui__hxf_put_cursor(f, a);
}

static void cui__hxf_typed(cui__hxf *f) {
    cui_ctx *ui = f->ui;
    ui->text_in_len = 0;
    ui->text_in[0] = 0;
    ui->focus_visible = true;   /* typing is keyboard use: show the cursor */
    f->reveal = true;
}

/* typing: hex digits in the hex column (high digit first, the low one finishes the byte), text in the text column;
 * insert mode, and the cell after the end, insert */
static void cui__hxf_type_cb(cui__hxf *f) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    cui_hex_selection *sel = f->sel;
    bool ins = *f->insert && !f->o->fixed_size, used = false;
    if (s->nibble && s->nibble_at != sel->cursor) s->nibble = false;
    if (s->text_col) {
        uint8_t buf[sizeof ui->text_in];
        size_t n = 0, at = sel->cursor;
        for (int i = 0; i < ui->text_in_len; i++) {
            uint8_t c = (uint8_t)ui->text_in[i];
            if (c >= 0x20 && c != 0x7F) buf[n++] = c;
        }
        if (n && f->o->fixed_size) n = at < f->size ? CUI_MIN(n, f->size - at) : 0;
        if (n) {
            cui__hxf_apply(f, ins || at >= f->size ? CUI_HEX_EDIT_INSERT : CUI_HEX_EDIT_OVERWRITE, at, buf, n, false);
            cui__hxf_put_cursor(f, at + n);
            used = true;
        }
        s->nibble = false;
    } else {
        for (int i = 0; i < ui->text_in_len; i++) {
            int v = cui__hex_value(ui->text_in[i]);
            if (v < 0) continue;
            size_t at = sel->cursor;
            uint8_t old = 0, b;
            if (!s->nibble) {
                if (at >= f->size && f->o->fixed_size) break;
                if (ins || at >= f->size) {
                    b = (uint8_t)(v << 4);
                    cui__hxf_apply(f, CUI_HEX_EDIT_INSERT, at, &b, 1, false);
                } else {
                    cui__hex_fetch(f->o, f->bytes, at, &old, 1);
                    b = (uint8_t)((v << 4) | (old & 0x0F));
                    cui__hxf_apply(f, CUI_HEX_EDIT_OVERWRITE, at, &b, 1, false);
                }
                s->nibble = true;
                s->nibble_at = at;
                cui__hxf_put_cursor(f, at);
            } else {
                cui__hex_fetch(f->o, f->bytes, at, &old, 1);
                b = (uint8_t)((old & 0xF0) | v);
                cui__hxf_apply(f, CUI_HEX_EDIT_OVERWRITE, at, &b, 1, true);
                s->nibble = false;
                cui__hxf_put_cursor(f, at + 1);
            }
            used = true;
        }
    }
    if (used) cui__hxf_typed(f);
}

/* clipboard text as bytes: in the hex column hex digit pairs ("89 50 4E 47", "0x89,0x50"), else (or when it is no
 * such list) the text's own bytes; *n of them, allocated (cui__free) */
static uint8_t *cui__hex_paste_bytes(cui_ctx *ui, const char *t, bool hex, size_t *n) {
    size_t len = strlen(t), k = 0;
    if (len > 4 * CUI__HEX_COPY_MAX) len = 4 * CUI__HEX_COPY_MAX;
    uint8_t *out = cui__alloc(ui, len ? len : 1);
    *n = 0;
    if (!out) return NULL;
    bool ok = hex;
    int hi = -1;
    for (size_t i = 0; ok && i < len; i++) {
        char c = t[i];
        int v = cui__hex_value(c);
        if (c == '0' && hi < 0 && i + 1 < len && (t[i + 1] == 'x' || t[i + 1] == 'X')) { i++; continue; }
        if (v >= 0) { if (hi < 0) hi = v; else { out[k++] = (uint8_t)(hi << 4 | v); hi = -1; } }
        else if (hi >= 0 || !(c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ';')) ok = false;
    }
    if (!ok || hi >= 0 || k == 0) { memcpy(out, t, len); k = len; }
    *n = k;
    return out;
}

/* the editing keys: Insert, Tab (the other column), Delete, Backspace, Ctrl+X, Ctrl+V */
static void cui__hxf_edit_keys(cui__hxf *f) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    cui_hex_selection *sel = f->sel;
    int mods = ui->mods;
    bool prim = (mods & CUI_MOD_PRIMARY) != 0, plain = !(mods & (CUI_MOD_CTRL | CUI_MOD_SUPER | CUI_MOD_ALT));
    bool sized = !f->o->fixed_size, before = f->res->edited;
    if (plain && sized && cui_key_pressed(ui, CUI_KEY_INSERT)) { *f->insert = !*f->insert; s->nibble = false; }
    if (!(mods & CUI_MOD_CTRL) && f->g.ascii && cui_key_pressed(ui, CUI_KEY_TAB)) {
        s->text_col = !s->text_col;
        s->nibble = false;
        ui->kpressed[CUI_KEY_TAB] = 0;
    }
    if (plain && sized && cui_key_pressed(ui, CUI_KEY_DELETE) && sel->length > 0) cui__hxf_delete_sel(f);
    if (plain && cui_key_pressed(ui, CUI_KEY_BACKSPACE)) {
        if (sized && sel->length > 1) cui__hxf_delete_sel(f);
        else if (sel->cursor > 0) {
            size_t a = sel->cursor - 1;
            if (sized) cui__hxf_apply(f, CUI_HEX_EDIT_DELETE, a, NULL, 1, false);
            cui__hxf_put_cursor(f, a);
        }
    }
    if (prim && sized && cui_key_pressed(ui, CUI_KEY_X) && sel->length > 0) {
        cui__hex_copy(ui, f->o, f->bytes, sel->start, sel->length, s->text_col);
        f->res->copied = true;
        cui__hxf_delete_sel(f);
    }
    const char *clip = prim && cui_key_pressed(ui, CUI_KEY_V) ? cui_get_clipboard_text(ui) : NULL;
    if (clip && clip[0]) {
        size_t n = 0;
        uint8_t *b = cui__hex_paste_bytes(ui, clip, !s->text_col, &n);
        bool many = sel->length > 1;
        size_t at = many ? sel->start : sel->cursor;
        if (b && *f->insert && sized) {
            if (many) cui__hxf_delete_sel(f);
            cui__hxf_apply(f, CUI_HEX_EDIT_INSERT, at, b, n, false);
        } else if (b) {
            if (!sized) n = at < f->size ? CUI_MIN(n, f->size - at) : 0;
            cui__hxf_apply(f, at >= f->size ? CUI_HEX_EDIT_INSERT : CUI_HEX_EDIT_OVERWRITE, at, b, n, false);
        }
        if (b && n) cui__hxf_put_cursor(f, at + n);
        cui__free(ui, b);
    }
    if (f->res->edited && !before) { s->nibble = false; f->reveal = true; }
}

/* keys while focused: arrows, pages, Home and End move the cursor (Shift selects), Ctrl+A,
 * Ctrl+C copies (Shift: as text), Escape clears the selection, hex digits edit */
static void cui__hxf_keys(cui__hxf *f) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    cui_hex_selection *sel = f->sel;
    size_t bpr = f->bpr;
    int mods = ui->mods;
    bool shift = (mods & CUI_MOD_SHIFT) != 0, prim = (mods & CUI_MOD_PRIMARY) != 0;
    bool whole = (mods & (CUI_MOD_CTRL | CUI_MOD_PRIMARY)) != 0;
    size_t cur = sel->cursor, to = cur, last = f->ncur - 1;
    size_t page = (size_t)CUI_MAX(1.0, floor(f->view_rows) - 1) * bpr;
    bool moved = false;
    if (cui_key_pressed(ui, CUI_KEY_LEFT)) { to = to > 0 ? to - 1 : 0; moved = true; }
    if (cui_key_pressed(ui, CUI_KEY_RIGHT)) { to = to < last ? to + 1 : last; moved = true; }
    if (cui_key_pressed(ui, CUI_KEY_UP)) { if (to >= bpr) to -= bpr; moved = true; }
    if (cui_key_pressed(ui, CUI_KEY_DOWN)) { to = last - to >= bpr ? to + bpr : (to / bpr < last / bpr ? last : to); moved = true; }
    if (cui_key_pressed(ui, CUI_KEY_PAGE_UP)) { to = to >= page ? to - page : to % bpr; moved = true; }
    if (cui_key_pressed(ui, CUI_KEY_PAGE_DOWN)) { to = last - to >= page ? to + page : last; moved = true; }
    if (cui_key_pressed(ui, CUI_KEY_HOME)) { to = whole ? 0 : to - to % bpr; moved = true; }
    if (cui_key_pressed(ui, CUI_KEY_END)) { to = whole ? last : CUI_MIN(last, to - to % bpr + bpr - 1); moved = true; }
    if (moved) {
        cui__hex_select(sel, shift ? cui__hex_anchor(sel) : to, to);
        cui__hxf_clamp_sel(f);
        s->nibble = false;
        f->reveal = true;
    }
    if (prim && cui_key_pressed(ui, CUI_KEY_A) && f->size > 0) cui__hex_select(sel, 0, f->size - 1);
    if (prim && cui_key_pressed(ui, CUI_KEY_C) && sel->length > 0) {
        cui__hex_copy(ui, f->o, f->bytes, sel->start, sel->length, f->o->on_edit ? s->text_col != shift : shift);
        f->res->copied = true;
    }
    if (cui_key_pressed(ui, CUI_KEY_ESCAPE) && sel->length > 0) {
        sel->length = 0;
        s->nibble = false;
        ui->kpressed[CUI_KEY_ESCAPE] = 0;
    }
    bool typing = ui->text_in_len > 0 && !(mods & (CUI_MOD_CTRL | CUI_MOD_SUPER | CUI_MOD_ALT));
    if (f->o->on_edit) {
        cui__hxf_edit_keys(f);
        if (typing) cui__hxf_type_cb(f);
    } else if (f->o->edit && typing) cui__hxf_type(f, last);
}

/* bring the cursor into view, then glide the scroll to its target; the scrollbar shows while
 * scrolling and while hovered or held */
static void cui__hxf_scroll(cui__hxf *f) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    double view_rows = f->view_rows, max_top = f->max_top;
    if (f->reveal && f->ncur > 0) {
        double row = (double)(f->sel->cursor / f->bpr);
        if (f->center && (row < s->target || row + 1 > s->target + view_rows)) s->target = row - view_rows * 0.5 + 0.5;
        else if (row < s->target) s->target = row;
        else if (row + 1 > s->target + view_rows) s->target = row + 1 - view_rows;
        ui->animating = true;
    }
    s->target = CUI_MAX(0.0, CUI_MIN(max_top, s->target));
    if (s->pos > max_top) s->pos = max_top;
    float motion = ui->theme.motion;
    if (motion <= 0 || ui->frame <= 1 || (ui->smooth_motion && f->reveal)) {
        s->pos = s->target;
        s->wheel_v = 0;
    } else if (ui->smooth_motion) {
        double points = (s->target - s->pos) * f->row_h;
        double step = cui__glide_step(ui, 0, points, &s->wheel_v);
        s->pos = step == points ? s->target : s->pos + step / f->row_h;
    }
    else {
        double a = 1.0 - exp(-(double)ui->step * 4.6 / (0.14 * (double)motion));
        s->pos += (s->target - s->pos) * a;
        if (fabs(s->pos - s->target) < 0.01) s->pos = s->target;
        else ui->animating = true;
    }
    bool recent = s->last_activity > 0 && ui->time - s->last_activity < 0.9;
    f->bar_hover = f->over_bar && (f->lr.hovered || s->bar_drag);
    bool show_bar = recent || f->bar_hover || s->bar_drag;
    if (recent) cui__wakeup_after(ui, (float)(0.9 - (ui->time - s->last_activity)) + 0.01f);
    cui__tween(ui, &s->bar_t, show_bar ? 1.0f : 0.0f, show_bar ? 0.12f : 0.3f);
}

/* the rows in sight, copied (the caller may change its bytes before painting), and the
 * ranges that reach them */
static void cui__hxf_visible(cui__hxf *f, cui__hex_paint *p, cui_color fg, bool dark) {
    cui_ctx *ui = f->ui;
    const cui_hex_view_opts *o = f->o;
    size_t size = f->size, bpr = f->bpr;
    double pos = f->s->pos;
    size_t first = (size_t)floor(pos);
    size_t last_row = (size_t)CUI_MIN((double)f->rows, ceil(pos + f->view_rows + (double)(2 * CUI__HEX_INSET) / f->row_h) + 1);
    if (first > last_row) first = last_row;
    size_t nb = first * bpr < size ? CUI_MIN(size - first * bpr, (last_row - first) * bpr) : 0;
    uint8_t *copy = cui__frame_alloc(ui, nb ? nb : 1);
    if (nb) cui__hex_fetch(o, f->bytes, first * bpr, copy, nb);
    p->bytes = copy;
    p->first_row = first;
    p->row_count = last_row - first;
    size_t va = first * bpr, vb = first * bpr + nb;
    int nm = 0;
    cui__hex_mark *marks = o->range_count > 0 && o->ranges ? cui__frame_alloc(ui, sizeof *marks * (size_t)o->range_count) : NULL;
    for (int i = 0; marks && i < o->range_count; i++) {
        const cui_hex_range *rg = &o->ranges[i];
        if (rg->length == 0 || rg->offset >= size) continue;
        size_t a = rg->offset, b = rg->length > size - a ? size : a + rg->length;
        if (b <= va || a >= vb) continue;
        cui_color tone = cui__tone_color(ui, rg->tone);
        marks[nm].a = a; marks[nm].b = b;
        marks[nm].tint = cui_alpha(tone, dark ? 0.22f : 0.15f);
        marks[nm].text = cui_mix(fg, tone, dark ? 0.22f : 0.30f);
        nm++;
    }
    p->marks = marks; p->nmarks = nm;
}

/* the rows' node and its paint data */
static int cui__hxf_build_rows(cui__hxf *f, cui_color bg, bool dark) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    cui_hex_selection *sel = f->sel;
    int body = cui__node_new(ui, f->lid);
    cui_node *bn = &ui->nodes[body];
    bn->w = CUI_FILL; bn->h = CUI_FILL;
    cui__mark_interactive(ui, body, CUI_IF_FOCUSABLE | CUI_IF_DRAG);
    cui__hex_paint *p = cui__frame_alloc(ui, sizeof *p);
    memset(p, 0, sizeof *p);
    p->g = f->g; p->sid = f->sid;
    p->bpr_req = f->bpr_req; p->ascii_req = !f->o->no_ascii;
    p->size = f->fsize; p->row_h = f->row_h; p->header_h = f->header_h; p->header = f->header;
    p->pos = s->pos; p->max_top = f->max_top; p->view_rows = f->view_rows;
    p->bar_t = s->bar_t; p->bar_big = f->bar_hover || s->bar_drag;
    p->size_bytes = f->size; p->base = f->o->base; p->empty = f->ncur == 0;
    p->hover = f->res->hovered;
    p->has_sel = sel->length > 0;
    p->sel_lo = sel->start; p->sel_hi = sel->start + (sel->length ? sel->length - 1 : 0);
    p->cursor = sel->cursor;
    p->show_cursor = ui->focus == f->lid && ui->focus_visible && f->ncur > 0;
    p->nibble = s->nibble && s->nibble_at == sel->cursor;
    p->editing = f->o->on_edit != NULL;
    p->text_col = p->editing && s->text_col && f->g.ascii;
    p->insert = p->editing && *f->insert && !f->o->fixed_size;
    cui_color fg = CUI_C(ui, FOREGROUND);
    p->fg = fg;
    p->muted = CUI_C(ui, TEXT_MUTED);
    p->secondary = CUI_C(ui, TEXT_SECONDARY);
    p->sel = ui->accent == CUI_ACCENT_NEUTRAL ? cui_mix(bg, fg, dark ? 0.20f : 0.13f) : cui_mix(bg, CUI_C(ui, ACCENT), dark ? 0.32f : 0.22f);
    p->hover_c = cui_alpha(fg, dark ? 0.14f : 0.09f);
    p->bar = ui->accent == CUI_ACCENT_NEUTRAL ? fg : CUI_C(ui, ACCENT);
    p->line = CUI_C(ui, BORDER);
    if (f->ncur > 0) cui__hxf_visible(f, p, fg, dark);
    bn->paint = cui__paint_hex;
    bn->paint_data = p;
    return body;
}

/* the label of the range under the pointer, as a tooltip over that byte */
static void cui__hxf_tooltip(cui__hxf *f, int body) {
    cui_ctx *ui = f->ui;
    cui__hex_state *s = f->s;
    const cui_hex_view_opts *o = f->o;
    cui_id tip = 0;
    if (f->res->hovered >= 0 && o->ranges && f->has_rect) {
        size_t at = (size_t)f->res->hovered;
        for (int i = o->range_count - 1; i >= 0; i--) {
            const cui_hex_range *rg = &o->ranges[i];
            if (!rg->label || !rg->label[0] || at < rg->offset || at - rg->offset >= rg->length || rg->offset >= f->size) continue;
            tip = f->lid ^ (0x9E3779B1u * (cui_id)(i + 1));
            size_t row = at / f->bpr;
            int col = (int)(at % f->bpr);
            float y = f->header_h + CUI__HEX_INSET + (float)((double)row - s->pos) * f->row_h;
            cui__open(ui, body);
            cui__absolute(ui, tip, cui__hex_cell_x(&f->g, col) - 3, y, 2.0f * f->g.cw + 6, f->row_h);
            cui__close(ui);
            unsigned long long n = (unsigned long long)CUI_MIN(rg->length, f->size - rg->offset);
            cui__tooltip_passive(ui, tip, cui__frame_printf(ui, "%s, %llu byte%s", rg->label, n, n == 1 ? "" : "s"));
            break;
        }
    }
    if (!tip && s->tip && ui->tooltip_id == s->tip) ui->tooltip_id = 0;   /* the next range waits its delay again */
    s->tip = tip;
}

static cui_hex_result cui__hex_view_ex_body(cui_ctx *ui, const char *id_str, const uint8_t *data, size_t size, cui_hex_selection *sel, const cui_hex_view_opts *o) {
    cui_hex_view_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_hex_result res;
    memset(&res, 0, sizeof res);
    res.hovered = -1;
    const uint8_t *bytes = o->edit && !o->on_edit ? o->edit : data;
    if (!bytes && !o->read) size = 0;
    cui__hxf f;
    memset(&f, 0, sizeof f);
    f.ui = ui; f.o = o; f.res = &res; f.bytes = bytes; f.size = size;
    f.elo = SIZE_MAX;
    f.ncur = size + (o->on_edit && !o->fixed_size ? 1 : 0);
    f.id = cui_make_id(ui, id_str);
    f.lid = f.id ^ 0x4E5B0D1u; f.sid = f.id ^ 0x4E5C011u;
    cui__hex_state *s = f.s = cui_state(ui, f.id ^ CUI__HEX_SALT, sizeof *s);
    f.insert = o->insert ? o->insert : &s->own_insert;
    if (!sel) sel = &s->own;
    f.sel = sel;
    cui__hxf_clamp_sel(&f);   /* keep the caller's selection inside the data */
    cui_hex_selection before = *sel;

    /* geometry */
    f.fsize = cui__fs(ui, o->size > 0 ? o->size : 12);
    f.row_h = roundf(f.fsize * 1.7f);
    f.cw = cui__text_width(ui, CUI_FONT_MONO, f.fsize, "0000000000000000", 16, true) / 16.0f;
    f.bpr_req = o->bytes_per_row == 8 || o->bytes_per_row == 32 ? o->bytes_per_row
                : o->bytes_per_row == 24 || o->bytes_per_row == 48 || o->bytes_per_row == 64 ? -o->bytes_per_row
                : o->bytes_per_row < 0 ? -64 : 16;   /* negative: the ladder (see cui__hex_fit) */
    /* offset digits: enough for the last address, at least 4, an even count */
    uint64_t last_addr = o->base + (f.ncur ? (uint64_t)f.ncur - 1 : 0);
    if (last_addr < o->base) last_addr = UINT64_MAX;   /* wrapped */
    int digits = 1;
    for (uint64_t v = last_addr >> 4; v; v >>= 4) digits++;
    digits = CUI_MAX(4, (digits + 1) & ~1);
    f.header = !o->no_header && f.ncur > 0;
    f.header_h = f.header ? f.row_h + 1 : 0;
    f.br = cui__prev_rect(ui, f.lid);
    bool known = cui__has_prev_rect(ui, f.lid);
    f.has_rect = known && f.br.w > 0;
    if (!known) ui->animating = true;   /* lay out again once the width is known */
    f.g = cui__hex_fit(f.cw, digits, f.bpr_req, !o->no_ascii, f.has_rect ? f.br.w : 0);
    f.bpr = (size_t)f.g.bpr;
    cui__hxf_size(&f);
    f.rows_top = f.br.y + f.header_h;

    /* input */
    cui__hxf_pointer(&f);
    if (s->goto_pending && f.ncur > 0) {   /* a go to from code */
        size_t off = CUI_MIN(s->goto_off, size ? size - 1 : 0);
        cui__hex_select(sel, off, off);
        cui__hxf_clamp_sel(&f);
        s->nibble = false;
        f.center = true;
    }
    s->goto_pending = false;
    f.reveal = f.center;
    if (ui->focus == f.lid && f.ncur > 0) cui__hxf_keys(&f);
    if (o->on_edit && ui->focus == f.lid && f.g.ascii) ui->tab_owner = f.lid;   /* Tab switches the column typed into */
    if (o->on_edit && f.res->edited) {
        res.edit_offset = f.elo;
        res.edit_length = f.ehi > f.elo ? f.ehi - f.elo : 0;
        cui_request_redraw(ui);
    }
    cui__hxf_scroll(&f);

    /* build */
    int outer = cui__node_new(ui, f.id);
    cui_node *on = &ui->nodes[outer];
    on->w = o->width.kind ? o->width : CUI_FILL;
    on->h = o->height < 0 ? CUI_FILL : CUI_PX(f.height);
    on->radius = CUI_CORNERS(ui->theme.radius_control);
    on->border = 1; on->border_color = CUI_C(ui, BORDER);
    bool dark = ui->mode == CUI_THEME_DARK;
    cui_color bg = dark ? cui_mix(CUI_C(ui, SURFACE), CUI_C(ui, BACKGROUND), 0.4f) : CUI_C(ui, SURFACE_MUTED);
    on->bg = bg;   /* the code block's surface */
    on->flags |= CUI_NF_CLIP;
    cui__open(ui, outer);
    int body = cui__hxf_build_rows(&f, bg, dark);
    cui__hxf_tooltip(&f, body);
    if (ui->focus == f.lid) cui__focus_ring(ui, outer, ui->focus_visible ? 1.0f : 0.0f);
    cui__close(ui);   /* outer */
    ui->last_id = f.id;

    res.selection = *sel;
    res.selection_changed = memcmp(&before, sel, sizeof before) != 0;
    res.size = f.size;
    res.text_column = o->on_edit && s->text_col && f.g.ascii;
    res.insert_mode = o->on_edit && *f.insert && !o->fixed_size;
    return res;
}
