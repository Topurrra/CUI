/* Exact, bounded history for a preserved swapchain buffer. The comparison
 * needs no texture reads. Any texture write invalidates every buffer. */
#ifndef CUI_D3D12_DAMAGE_H
#define CUI_D3D12_DAMAGE_H
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char *bytes;
    size_t cap, vbytes, ibytes, cbytes;
    cui_texture atlas;
    cui_color clear;
    bool valid;
} cui__frame_history;

typedef struct { int x0, y0, x1, y1; } cui__damage;

static cui__damage cui__frame_damage(cui__frame_history *prev, const cui_draw_data *dd) {
    const size_t limit = 256u * 1024u;
    cui__damage full = {0, 0, dd->width_px, dd->height_px}, area = full;
    bool valid = prev->valid;
    prev->valid = false;
    if ((size_t)dd->vertex_count > limit / sizeof(cui_vertex) ||
        (size_t)dd->index_count > limit / sizeof(uint32_t) ||
        (size_t)dd->command_count > limit / sizeof(cui_draw_cmd) ||
        !dd->index_count || dd->index_count % 3 || !dd->vertex_count || !dd->command_count) return full;
    size_t vb = sizeof(cui_vertex) * dd->vertex_count;
    size_t ib = sizeof(uint32_t) * dd->index_count;
    size_t cb = sizeof(cui_draw_cmd) * dd->command_count;
    size_t size = vb + ib + cb;
    if (size > limit) return full;
    if (size > prev->cap) {
        size_t cap = (size + 4095) & ~(size_t)4095;
        unsigned char *p = realloc(prev->bytes, cap);
        if (!p) return full;
        prev->bytes = p;
        prev->cap = cap;
        valid = false;
    }
    uint32_t first = 0, end = (uint32_t)dd->vertex_count;
    const cui_vertex *old = (const cui_vertex *)prev->bytes;
    if (valid && vb == prev->vbytes && ib == prev->ibytes && cb == prev->cbytes &&
        prev->atlas == dd->font_atlas && !memcmp(&prev->clear, &dd->clear_color, sizeof prev->clear) &&
        !memcmp(prev->bytes + vb, dd->indices, ib) && !memcmp(prev->bytes + vb + ib, dd->commands, cb)) {
        if (!memcmp(old, dd->vertices, vb)) {
            prev->valid = true;
            return (cui__damage){0, 0, 0, 0};
        }
        /* A caret, tab or highlight usually changes only a small run. Skip
         * equal blocks on both sides, including when copying history back.
         * Indices need not be sorted or refer to adjacent vertices. */
        const uint32_t block = 32;
        while (end - first >= block &&
               !memcmp(old + first, dd->vertices + first, block * sizeof *old)) first += block;
        while (end - first >= block &&
               !memcmp(old + end - block, dd->vertices + end - block, block * sizeof *old)) end -= block;
        /* Cover the old and new bounds of every affected triangle. Include
         * unchanged vertices of those triangles and all overlapping layers. */
        float x0 = (float)full.x1, y0 = (float)full.y1, x1 = 0, y1 = 0;
        for (int i = 0; i < dd->index_count; i += 3) {
            const uint32_t *ix = dd->indices + i;
            if (ix[0] < first && ix[1] < first && ix[2] < first) continue;
            bool changed = false;
            for (int j = 0; j < 3; ++j) {
                if (ix[j] >= (uint32_t)dd->vertex_count) return full;
                if (!changed && ix[j] >= first && ix[j] < end &&
                    memcmp(old + ix[j], dd->vertices + ix[j], sizeof *old)) changed = true;
            }
            if (!changed) continue;
            for (int j = 0; j < 6; ++j) {
                const cui_vertex *v = (j < 3 ? old : dd->vertices) + ix[j % 3];
                if (!isfinite(v->x) || !isfinite(v->y)) return full;
                if (v->x < x0) x0 = v->x;
                if (v->x > x1) x1 = v->x;
                if (v->y < y0) y0 = v->y;
                if (v->y > y1) y1 = v->y;
            }
        }
        if (x0 <= x1 && y0 <= y1) {
            area.x0 = x0 < 1 ? 0 : (int)floorf(x0) - 1;
            area.y0 = y0 < 1 ? 0 : (int)floorf(y0) - 1;
            area.x1 = x1 >= full.x1 - 1 ? full.x1 : (int)ceilf(x1) + 1;
            area.y1 = y1 >= full.y1 - 1 ? full.y1 : (int)ceilf(y1) + 1;
        }
    } else {
        memcpy(prev->bytes + vb, dd->indices, ib);
        memcpy(prev->bytes + vb + ib, dd->commands, cb);
    }
    memcpy(prev->bytes + first * sizeof *old, dd->vertices + first, (end - first) * sizeof *old);
    prev->vbytes = vb; prev->ibytes = ib; prev->cbytes = cb;
    prev->atlas = dd->font_atlas;
    prev->clear = dd->clear_color;
    prev->valid = true;
    return area;
}
#endif
