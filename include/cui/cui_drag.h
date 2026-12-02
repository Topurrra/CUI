/* cui_drag.h: dragging and resizing, opt in. Nothing in CUI calls it; an app that wants to move or resize its own blocks
 * (a page of widgets, a dashboard) includes this header and uses what it needs. It keeps no state of its own: the caller
 * holds one `cui_drag` per drag surface (zero it at start), and everything else is plain geometry, so a layout is decided
 * by the app and stays testable without a window.
 *
 *   static cui_drag drag;
 *   cui_drag_event e = cui_drag_area(ui, &drag, "grip", grip_rect, CUI_CURSOR_MOVE);   // one call per handle, each frame
 *   if (e.phase == CUI_DRAG_MOVE) ... paint a ghost at the pointer; e.delta is the distance since the press
 *   if (e.phase == CUI_DRAG_DROP) ... commit: cui_drag_slot() says where it lands, cui_drag_reorder() moves it
 *
 * A press on the handle that moves less than 4 points is not a drag (a click goes on working); Escape cancels a drag in
 * progress (the press is taken: the key does nothing else that frame); the drag follows the pointer until the
 * button is released, also outside the window's content. Rects come from the previous frame (cui_get_rect), so a handle
 * works from the second frame it is drawn. */
#ifndef CUI_DRAG_H
#define CUI_DRAG_H

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cui_drag_phase {
    CUI_DRAG_NONE = 0,      /* nothing to report (idle, or a press that has not become a drag yet) */
    CUI_DRAG_START,         /* the pointer moved past the threshold; delta already counts from the press */
    CUI_DRAG_MOVE,          /* each later frame while the button is held */
    CUI_DRAG_DROP,          /* the button was released: commit */
    CUI_DRAG_CANCEL         /* Escape: put everything back */
} cui_drag_phase;

typedef struct cui_drag_event {
    cui_drag_phase phase;
    cui_vec2 delta;         /* pointer minus where it was pressed */
    cui_vec2 pos;           /* the pointer now */
    cui_vec2 origin;        /* where it was pressed */
} cui_drag_event;

/* The caller's memory for one drag surface: zeroed at start, never read by the caller. */
typedef struct cui_drag {
    cui_id active;          /* the handle being pressed or dragged, 0 none */
    cui_vec2 origin;
    bool dragging;
} cui_drag;

/* A handle: the rect r (screen points, this frame's layout) reacts to a press and drag. `id` names it (a string made
 * into an id in the current scope); cursor is shown over it and while dragging (CUI_CURSOR_MOVE, CUI_CURSOR_RESIZE_EW...). */
CUI_API cui_drag_event cui_drag_area(cui_ctx *ui, cui_drag *d, const char *id, cui_rect r, cui_cursor cursor);
CUI_API bool cui_drag_active(const cui_drag *d);                     /* a handle of d is being dragged now */
CUI_API bool cui_drag_is(const cui_drag *d, cui_ctx *ui, const char *id);   /* ... and it is this one */

/* ---- geometry (no ui, no state) ---- */

/* Where a dragged block lands in a flowing layout: rects[0..n) are the blocks in order as drawn, `from` the dragged one,
 * p the pointer. The result is the index the block takes once it is moved (cui_drag_reorder): the block under the pointer,
 * else the one whose centre is nearest (rows count double: a block in the row above is nearer than one far to the side).
 * Blocks with no size (hidden) are skipped. Returns from when there is nothing to land on. */
CUI_API int cui_drag_slot(const cui_rect *rects, int n, int from, cui_vec2 p);
/* Moves order[from] to index `to`, the ones between shift by one. Out-of-range does nothing; true when it changed. */
CUI_API bool cui_drag_reorder(int *order, int n, int from, int to);
/* A grid of `cols` equal columns across `total` points with `gap` between them: the width of a block spanning `span`. */
CUI_API float cui_drag_span_width(int span, int cols, float total, float gap);
/* ... and the span (min..max, itself at most cols) whose width is nearest to `width`: what a resize handle dragged to
 * that width means. The result snaps, so the block never has an odd size. */
CUI_API int cui_drag_span_for(float width, int cols, float total, float gap, int min, int max);

#ifdef __cplusplus
}
#endif

#endif
