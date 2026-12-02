/* cui_drag.c: dragging and resizing helpers (include/cui/cui_drag.h), opt in. Public API only: a handle that reports a
 * drag, and the geometry that turns a drag into a new order or a new span. */
#include <cui/cui_drag.h>

#include <math.h>
#include <string.h>

#define CUI__DRAG_THRESHOLD 4.0f

static bool cui__drag_inside(cui_rect r, cui_vec2 p) { return p.x >= r.x && p.x < r.x + r.w && p.y >= r.y && p.y < r.y + r.h; }

cui_drag_event cui_drag_area(cui_ctx *ui, cui_drag *d, const char *id, cui_rect r, cui_cursor cursor) {
    cui_drag_event e;
    memset(&e, 0, sizeof e);
    cui_id me = cui_make_id(ui, id);
    cui_vec2 m = cui_mouse_pos(ui);
    e.pos = m;
    if (!d->active) {
        if (r.w > 0 && r.h > 0 && cui__drag_inside(r, m)) {
            cui_set_cursor(ui, cursor);
            if (cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) { d->active = me; d->origin = m; d->dragging = false; }
        }
        e.origin = d->origin;
        return e;
    }
    if (d->active != me) return e;               /* another handle of this surface is being pressed */
    e.origin = d->origin;
    e.delta = (cui_vec2){ m.x - d->origin.x, m.y - d->origin.y };
    cui_set_cursor(ui, cursor);
    if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) {
        cui_key_consume(ui, CUI_KEY_ESCAPE);
        e.phase = d->dragging ? CUI_DRAG_CANCEL : CUI_DRAG_NONE;
        d->active = 0;
        d->dragging = false;
        return e;
    }
    if (!cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        e.phase = d->dragging ? CUI_DRAG_DROP : CUI_DRAG_NONE;
        d->active = 0;
        d->dragging = false;
        return e;
    }
    if (!d->dragging) {
        if (fabsf(e.delta.x) < CUI__DRAG_THRESHOLD && fabsf(e.delta.y) < CUI__DRAG_THRESHOLD) return e;
        d->dragging = true;
        e.phase = CUI_DRAG_START;        /* delta stays the distance from the press: the grabbed point stays under the pointer */
        return e;
    }
    e.phase = CUI_DRAG_MOVE;
    return e;
}

bool cui_drag_active(const cui_drag *d) { return d && d->active && d->dragging; }

bool cui_drag_is(const cui_drag *d, cui_ctx *ui, const char *id) { return cui_drag_active(d) && d->active == cui_make_id(ui, id); }

int cui_drag_slot(const cui_rect *rects, int n, int from, cui_vec2 p) {
    if (!rects || n <= 0 || from < 0 || from >= n) return from;
    int best = from;
    float best_d = 1e30f;
    for (int i = 0; i < n; i++) {
        if (rects[i].w <= 0 || rects[i].h <= 0) continue;
        if (cui__drag_inside(rects[i], p)) return i;
        float cx = rects[i].x + rects[i].w * 0.5f, cy = rects[i].y + rects[i].h * 0.5f;
        float dx = (p.x - cx), dy = (p.y - cy) * 2.0f;
        float dd = dx * dx + dy * dy;
        if (dd < best_d) { best_d = dd; best = i; }
    }
    return best;
}

bool cui_drag_reorder(int *order, int n, int from, int to) {
    if (!order || from < 0 || to < 0 || from >= n || to >= n || from == to) return false;
    int item = order[from];
    if (to > from) memmove(&order[from], &order[from + 1], sizeof(int) * (size_t)(to - from));
    else memmove(&order[to + 1], &order[to], sizeof(int) * (size_t)(from - to));
    order[to] = item;
    return true;
}

float cui_drag_span_width(int span, int cols, float total, float gap) {
    if (cols < 1) cols = 1;
    if (span < 1) span = 1;
    if (span > cols) span = cols;
    float col = (total - gap * (float)(cols - 1)) / (float)cols;
    return col * (float)span + gap * (float)(span - 1);
}

int cui_drag_span_for(float width, int cols, float total, float gap, int min, int max) {
    if (cols < 1) cols = 1;
    if (max < 1 || max > cols) max = cols;
    if (min < 1) min = 1;
    if (min > max) min = max;
    int best = min;
    float best_d = 1e30f;
    for (int s = min; s <= max; s++) {
        float d = fabsf(cui_drag_span_width(s, cols, total, gap) - width);
        if (d < best_d) { best_d = d; best = s; }
    }
    return best;
}
