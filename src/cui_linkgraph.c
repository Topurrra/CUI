/* Link graph: things that link to each other (notes and their links, pages, people) as dots and lines placed by a
 * force simulation, the way note apps draw a vault. Linked dots pull together, every dot pushes the others away
 * (Barnes-Hut, so a few thousand dots stay cheap), and a weak pull to the middle keeps loose dots near. The simulation
 * cools down and stops: once it has settled the graph asks for no more frames. cui_link_graph_layout runs the same
 * simulation without a context, so an app can settle a big graph on a worker first. */
#include "cui_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CUI__LG_LINK_DIST   34.0f      /* rest length of a link, canvas points */
#define CUI__LG_CHARGE     -46.0f      /* push between two dots */
#define CUI__LG_GRAVITY     0.035f     /* pull to the origin */
#define CUI__LG_KEEP        0.6f       /* velocity kept from one tick to the next */
#define CUI__LG_ALPHA_DECAY 0.0228f    /* about 300 ticks from hot to settled */
#define CUI__LG_ALPHA_MIN   0.001f
#define CUI__LG_THETA2      0.81f      /* Barnes-Hut: a cell this much smaller than its distance counts as one body */
#define CUI__LG_DEPTH       24
#define CUI__LG_DRAG        4.0f
#define CUI__LG_PAD         28.0f

/* ======================================================================== */
/* The simulation (no context: also used by cui_link_graph_layout)          */
/* ======================================================================== */

typedef struct {
    float cx, cy, x0, y0, size, mass;
    int child[4];
    int body;                          /* leaf: the first body of its chain (next[]); internal: -1 */
} cui__lg_quad;

typedef struct {
    int n, ne;
    float *x, *y, *vx, *vy;
    int *from, *to;                    /* edges; self loops and bad indices left out */
    int *deg;
    unsigned char *fixed;
    cui__lg_quad *quad;
    int quad_cap, nq;
    int *next, *idx, *tmp;             /* leaf chains, and scratch for the tree build */
} cui__lg_sim;

static void *cui__lg_alloc(cui_ctx *ui, size_t n) {
    void *p = ui ? cui__alloc(ui, n ? n : 1) : malloc(n ? n : 1);
    if (p) memset(p, 0, n ? n : 1);
    return p;
}
static void cui__lg_free_mem(cui_ctx *ui, void *p) {
    if (!p) return;
    if (ui) cui__free(ui, p); else free(p);
}

static void cui__lg_sim_free(cui_ctx *ui, cui__lg_sim *s) {
    void *ptrs[] = { s->x, s->y, s->vx, s->vy, s->from, s->to, s->deg, s->fixed, s->quad, s->next, s->idx, s->tmp };
    for (size_t i = 0; i < sizeof ptrs / sizeof ptrs[0]; i++) cui__lg_free_mem(ui, ptrs[i]);
    memset(s, 0, sizeof *s);
}

static bool cui__lg_sim_init(cui_ctx *ui, cui__lg_sim *s, int n, const cui_graph_edge *edges, int ne) {
    memset(s, 0, sizeof *s);
    size_t nn = (size_t)(n > 0 ? n : 1), ee = (size_t)(ne > 0 ? ne : 1);
    s->n = n;
    s->x = cui__lg_alloc(ui, sizeof(float) * nn); s->y = cui__lg_alloc(ui, sizeof(float) * nn);
    s->vx = cui__lg_alloc(ui, sizeof(float) * nn); s->vy = cui__lg_alloc(ui, sizeof(float) * nn);
    s->deg = cui__lg_alloc(ui, sizeof(int) * nn); s->fixed = cui__lg_alloc(ui, nn);
    s->next = cui__lg_alloc(ui, sizeof(int) * nn); s->idx = cui__lg_alloc(ui, sizeof(int) * nn); s->tmp = cui__lg_alloc(ui, sizeof(int) * nn);
    s->from = cui__lg_alloc(ui, sizeof(int) * ee); s->to = cui__lg_alloc(ui, sizeof(int) * ee);
    s->quad_cap = 8 * (int)nn + 64;
    s->quad = cui__lg_alloc(ui, sizeof(cui__lg_quad) * (size_t)s->quad_cap);
    if (!s->x || !s->y || !s->vx || !s->vy || !s->deg || !s->fixed || !s->next || !s->idx || !s->tmp || !s->from || !s->to || !s->quad) {
        cui__lg_sim_free(ui, s);
        return false;
    }
    for (int k = 0; k < ne; k++) {
        int a = edges[k].from, b = edges[k].to;
        if (a < 0 || b < 0 || a >= n || b >= n || a == b) continue;
        s->from[s->ne] = a; s->to[s->ne] = b; s->ne++;
        s->deg[a]++; s->deg[b]++;
    }
    return true;
}

/* the start position of dot i when nothing better is known: a sunflower spiral */
static void cui__lg_seed(int i, float *x, float *y) {
    float r = 10.0f * sqrtf(0.5f + (float)i), a = (float)i * 2.39996323f;
    *x = r * cosf(a); *y = r * sinf(a);
}

static float cui__lg_jiggle(int i, int j) {
    uint32_t h = (uint32_t)i * 2654435761u ^ (uint32_t)j * 40503u;
    return ((float)((h >> 16) & 0xff) / 255.0f - 0.5f) * 1e-3f;
}

static int cui__lg_quad_new(cui__lg_sim *s, float x0, float y0, float size) {
    if (s->nq >= s->quad_cap) return -1;
    cui__lg_quad *q = &s->quad[s->nq];
    q->x0 = x0; q->y0 = y0; q->size = size;
    q->cx = q->cy = q->mass = 0;
    q->child[0] = q->child[1] = q->child[2] = q->child[3] = -1;
    q->body = -1;
    return s->nq++;
}

/* builds the cell q over the bodies idx[0..count) */
static void cui__lg_build(cui__lg_sim *s, int q, int *idx, int count, int depth) {
    cui__lg_quad *Q = &s->quad[q];
    float sx = 0, sy = 0;
    for (int k = 0; k < count; k++) { sx += s->x[idx[k]]; sy += s->y[idx[k]]; }
    Q->mass = (float)count;
    Q->cx = sx / (float)count; Q->cy = sy / (float)count;
    bool leaf = count == 1 || depth >= CUI__LG_DEPTH || Q->size < 1e-3f || s->nq + 4 > s->quad_cap;
    if (leaf) {
        Q->body = idx[0];
        for (int k = 0; k < count; k++) s->next[idx[k]] = k + 1 < count ? idx[k + 1] : -1;
        return;
    }
    float h = Q->size * 0.5f, mx = Q->x0 + h, my = Q->y0 + h;
    int cnt[4] = { 0, 0, 0, 0 }, start[4];
    for (int k = 0; k < count; k++) { int b = idx[k]; cnt[(s->x[b] >= mx) | ((s->y[b] >= my) << 1)]++; }
    start[0] = 0; start[1] = cnt[0]; start[2] = cnt[0] + cnt[1]; start[3] = start[2] + cnt[2];
    int pos[4] = { start[0], start[1], start[2], start[3] };
    for (int k = 0; k < count; k++) { int b = idx[k]; s->tmp[pos[(s->x[b] >= mx) | ((s->y[b] >= my) << 1)]++] = b; }
    memcpy(idx, s->tmp, sizeof(int) * (size_t)count);
    float x0 = Q->x0, y0 = Q->y0;
    for (int c = 0; c < 4; c++) {
        if (!cnt[c]) continue;
        int ch = cui__lg_quad_new(s, x0 + ((c & 1) ? h : 0), y0 + ((c & 2) ? h : 0), h);
        s->quad[q].child[c] = ch;           /* s->quad does not move (fixed capacity) */
        cui__lg_build(s, ch, idx + start[c], cnt[c], depth + 1);
    }
}

static void cui__lg_tick(cui__lg_sim *s, float alpha) {
    int n = s->n;
    if (n <= 0) return;
    /* links: pull toward the rest length, the end with fewer links moves more */
    for (int k = 0; k < s->ne; k++) {
        int a = s->from[k], b = s->to[k];
        float dx = s->x[b] + s->vx[b] - s->x[a] - s->vx[a], dy = s->y[b] + s->vy[b] - s->y[a] - s->vy[a];
        if (dx == 0 && dy == 0) { dx = cui__lg_jiggle(a, b); dy = cui__lg_jiggle(b, a); }
        float l = sqrtf(dx * dx + dy * dy);
        int da = s->deg[a], db = s->deg[b];
        float strength = 1.0f / (float)(da < db ? da : db);
        float f = (l - CUI__LG_LINK_DIST) / l * alpha * strength;
        dx *= f; dy *= f;
        float bias = (float)da / (float)(da + db);
        s->vx[b] -= dx * bias; s->vy[b] -= dy * bias;
        s->vx[a] += dx * (1 - bias); s->vy[a] += dy * (1 - bias);
    }
    /* every dot pushes the others away, through a quadtree */
    float minx = s->x[0], maxx = s->x[0], miny = s->y[0], maxy = s->y[0];
    for (int i = 1; i < n; i++) {
        minx = fminf(minx, s->x[i]); maxx = fmaxf(maxx, s->x[i]);
        miny = fminf(miny, s->y[i]); maxy = fmaxf(maxy, s->y[i]);
    }
    float size = fmaxf(maxx - minx, maxy - miny) + 1.0f;
    s->nq = 0;
    for (int i = 0; i < n; i++) s->idx[i] = i;
    int root = cui__lg_quad_new(s, minx - 0.5f, miny - 0.5f, size);
    cui__lg_build(s, root, s->idx, n, 0);
    int stack[4 * CUI__LG_DEPTH + 16];
    for (int i = 0; i < n; i++) {
        float xi = s->x[i], yi = s->y[i], fx = 0, fy = 0;
        int sp = 0;
        stack[sp++] = root;
        while (sp > 0) {
            const cui__lg_quad *Q = &s->quad[stack[--sp]];
            float dx = Q->cx - xi, dy = Q->cy - yi, l2 = dx * dx + dy * dy;
            if (Q->body < 0) {
                if (Q->size * Q->size < CUI__LG_THETA2 * l2) {
                    if (l2 < 1) l2 = sqrtf(l2 > 1e-12f ? l2 : 1e-12f);
                    float f = CUI__LG_CHARGE * Q->mass / l2;
                    fx += dx * f; fy += dy * f;
                    continue;
                }
                for (int c = 0; c < 4; c++)
                    if (Q->child[c] >= 0 && sp < (int)(sizeof stack / sizeof stack[0])) stack[sp++] = Q->child[c];
                continue;
            }
            for (int b = Q->body; b >= 0; b = s->next[b]) {
                if (b == i) continue;
                float ex = s->x[b] - xi, ey = s->y[b] - yi;
                if (ex == 0 && ey == 0) { ex = cui__lg_jiggle(i, b); ey = cui__lg_jiggle(b, i); }
                float m2 = ex * ex + ey * ey;
                if (m2 < 1) m2 = sqrtf(m2);
                float f = CUI__LG_CHARGE / m2;
                fx += ex * f; fy += ey * f;
            }
        }
        s->vx[i] += fx * alpha; s->vy[i] += fy * alpha;
    }
    /* a weak pull to the middle, then move */
    for (int i = 0; i < n; i++) {
        if (s->fixed[i]) { s->vx[i] = s->vy[i] = 0; continue; }
        s->vx[i] += -s->x[i] * CUI__LG_GRAVITY * alpha;
        s->vy[i] += -s->y[i] * CUI__LG_GRAVITY * alpha;
        s->vx[i] *= CUI__LG_KEEP; s->vy[i] *= CUI__LG_KEEP;
        s->x[i] += s->vx[i]; s->y[i] += s->vy[i];
    }
}

int cui_link_graph_layout(float *xy, int node_count, const cui_graph_edge *edges, int edge_count, float heat) {
    if (!xy || node_count <= 0) return 0;
    if (!edges || edge_count < 0) edge_count = 0;
    cui__lg_sim s;
    if (!cui__lg_sim_init(NULL, &s, node_count, edges, edge_count)) return -1;
    bool all_zero = true;
    for (int i = 0; i < 2 * node_count && all_zero; i++) all_zero = xy[i] == 0;
    for (int i = 0; i < node_count; i++) {
        if (all_zero) cui__lg_seed(i, &s.x[i], &s.y[i]);
        else { s.x[i] = xy[2 * i]; s.y[i] = xy[2 * i + 1]; }
    }
    float alpha = heat > 0 ? fminf(heat, 1.0f) : 1.0f;
    int ticks = 0;
    while (alpha >= CUI__LG_ALPHA_MIN && ticks < 10000) {
        alpha += (0 - alpha) * CUI__LG_ALPHA_DECAY;
        cui__lg_tick(&s, alpha);
        ticks++;
    }
    for (int i = 0; i < node_count; i++) { xy[2 * i] = s.x[i]; xy[2 * i + 1] = s.y[i]; }
    cui__lg_sim_free(NULL, &s);
    return ticks;
}

/* ======================================================================== */
/* The component                                                            */
/* ======================================================================== */

typedef struct {
    bool init, fit, auto_fit;
    int own_sel;
    uint32_t key;
    cui__lg_sim sim;
    char *labels;                      /* every label, each ending in 0 */
    int *label_at;                     /* offset of each label in labels */
    uint32_t *label_hash;
    int *order;                        /* the dots by number of links, most first: who gets a label first */
    float alpha, alpha_target;
    float px, py, zoom;
    int mode;                          /* 0 idle, 1 pressed, 2 panning, 3 dragging a dot */
    float press_x, press_y, last_x, last_y;
    int press_node;
    float focus;
} cui__lg_state;

static void cui__lg_state_clear(cui_ctx *ui, cui__lg_state *s) {
    cui__lg_sim_free(ui, &s->sim);
    cui__lg_free_mem(ui, s->labels); cui__lg_free_mem(ui, s->label_at);
    cui__lg_free_mem(ui, s->label_hash); cui__lg_free_mem(ui, s->order);
    s->labels = NULL; s->label_at = NULL; s->label_hash = NULL; s->order = NULL;
}
static void cui__lg_dtor(cui_ctx *ui, void *data) { cui__lg_state_clear(ui, data); }

static const char *cui__lg_label(const cui__lg_state *s, int i) { return s->labels + s->label_at[i]; }

static uint32_t cui__lg_key(const cui_link_node *nodes, int n, const cui_graph_edge *edges, int ne, const float *start) {
    uint32_t h = cui__hash(&n, sizeof n, 0x11A6u);
    h = cui__hash(&ne, sizeof ne, h);
    for (int i = 0; i < n; i++) h = cui__hash_str(nodes[i].label ? nodes[i].label : "", h);
    if (ne > 0) h = cui__hash(edges, sizeof(cui_graph_edge) * (size_t)ne, h);
    if (start && n > 0) h = cui__hash(start, sizeof(float) * 2 * (size_t)n, h ^ 0x57A27u);
    return h;
}

static const int *g_cui__lg_deg;       /* qsort has no context: the degrees go through this (UI thread only) */
static int cui__lg_cmp(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    int d = g_cui__lg_deg[y] - g_cui__lg_deg[x];
    return d ? d : x - y;
}

/* a new graph: the dots keep their places by label, new dots start beside a known neighbour */
static void cui__lg_rebuild(cui_ctx *ui, cui__lg_state *s, const cui_link_node *nodes, int n, const cui_graph_edge *edges, int ne, const float *start) {
    cui__lg_state old = *s;
    cui__lg_sim sim;
    if (!cui__lg_sim_init(ui, &sim, n, edges, ne)) return;
    size_t total = 0;
    for (int i = 0; i < n; i++) total += strlen(nodes[i].label ? nodes[i].label : "") + 1;
    char *labels = cui__lg_alloc(ui, total);
    int *at = cui__lg_alloc(ui, sizeof(int) * (size_t)(n > 0 ? n : 1));
    uint32_t *lh = cui__lg_alloc(ui, sizeof(uint32_t) * (size_t)(n > 0 ? n : 1));
    int *order = cui__lg_alloc(ui, sizeof(int) * (size_t)(n > 0 ? n : 1));
    size_t off = 0;
    for (int i = 0; i < n; i++) {
        const char *l = nodes[i].label ? nodes[i].label : "";
        size_t len = strlen(l);
        memcpy(labels + off, l, len + 1);
        at[i] = (int)off; off += len + 1;
        lh[i] = cui__hash_str(l, 0x1AB3u);
        order[i] = i;
    }
    g_cui__lg_deg = sim.deg;
    if (n > 1) qsort(order, (size_t)n, sizeof(int), cui__lg_cmp);
    /* positions */
    int matched = 0;
    unsigned char *known = cui__frame_alloc(ui, (size_t)(n > 0 ? n : 1));
    memset(known, 0, (size_t)(n > 0 ? n : 1));
    if (start) {
        for (int i = 0; i < n; i++) { sim.x[i] = start[2 * i]; sim.y[i] = start[2 * i + 1]; known[i] = 1; }
        matched = n;
    } else if (old.sim.n > 0 && old.labels) {
        int cap = 16;
        while (cap < old.sim.n * 2) cap <<= 1;
        int *table = cui__frame_alloc(ui, sizeof(int) * (size_t)cap);
        for (int k = 0; k < cap; k++) table[k] = -1;
        for (int j = 0; j < old.sim.n; j++) {
            uint32_t p = old.label_hash[j] & (uint32_t)(cap - 1);
            while (table[p] >= 0) p = (p + 1) & (uint32_t)(cap - 1);
            table[p] = j;
        }
        for (int i = 0; i < n; i++) {
            uint32_t p = lh[i] & (uint32_t)(cap - 1);
            for (; table[p] != -1; p = (p + 1) & (uint32_t)(cap - 1)) {
                int j = table[p];
                if (j < 0) continue;     /* taken by an earlier dot of the same name */
                if (old.label_hash[j] == lh[i] && strcmp(old.labels + old.label_at[j], labels + at[i]) == 0) {
                    sim.x[i] = old.sim.x[j]; sim.y[i] = old.sim.y[j];
                    known[i] = 1; matched++;
                    table[p] = -2;       /* a second dot of the same name is new */
                    break;
                }
            }
        }
    }
    for (int i = 0; i < n; i++) {
        if (known[i]) continue;
        int near = -1;
        for (int k = 0; k < sim.ne && near < 0; k++) {
            if (sim.from[k] == i && known[sim.to[k]]) near = sim.to[k];
            else if (sim.to[k] == i && known[sim.from[k]]) near = sim.from[k];
        }
        if (near >= 0) {
            sim.x[i] = sim.x[near] + CUI__LG_LINK_DIST * 0.5f * cosf((float)i * 2.39996323f);
            sim.y[i] = sim.y[near] + CUI__LG_LINK_DIST * 0.5f * sinf((float)i * 2.39996323f);
        } else {
            cui__lg_seed(i, &sim.x[i], &sim.y[i]);
        }
    }
    int old_n = old.sim.n;
    cui__lg_state_clear(ui, &old);
    s->sim = sim; s->labels = labels; s->label_at = at; s->label_hash = lh; s->order = order;
    if (start) s->alpha = 0;
    else if (n == 0 || matched == 0) s->alpha = 1;
    else s->alpha = matched == n ? 0.12f : 0.4f;
    s->alpha_target = 0;
    if (matched == 0 || old_n == 0) { s->fit = true; s->auto_fit = !start; }
    s->mode = 0;
}

static void cui__lg_bounds(const cui__lg_sim *m, float *x0, float *y0, float *x1, float *y1) {
    *x0 = *y0 = 1e30f; *x1 = *y1 = -1e30f;
    for (int i = 0; i < m->n; i++) {
        *x0 = fminf(*x0, m->x[i]); *x1 = fmaxf(*x1, m->x[i]);
        *y0 = fminf(*y0, m->y[i]); *y1 = fmaxf(*y1, m->y[i]);
    }
    if (m->n == 0) { *x0 = *y0 = 0; *x1 = *y1 = 0; }
}

static void cui__lg_fit(cui__lg_state *s, cui_rect R) {
    float x0, y0, x1, y1;
    cui__lg_bounds(&s->sim, &x0, &y0, &x1, &y1);
    float gw = fmaxf(x1 - x0, 1), gh = fmaxf(y1 - y0, 1);
    float z = fminf((R.w - 2 * CUI__LG_PAD) / gw, (R.h - 2 * CUI__LG_PAD) / gh);
    s->zoom = CUI_CLAMP(z, 0.08f, 2.0f);
    s->px = R.w * 0.5f - (x0 + x1) * 0.5f * s->zoom;
    s->py = R.h * 0.5f - (y0 + y1) * 0.5f * s->zoom;
}

static void cui__lg_zoom_at(cui__lg_state *s, float nz, float x, float y) {   /* x, y from the panel's corner */
    nz = CUI_CLAMP(nz, 0.05f, 8.0f);
    float gx = (x - s->px) / s->zoom, gy = (y - s->py) / s->zoom;
    s->zoom = nz;
    s->px = x - gx * nz; s->py = y - gy * nz;
}

/* a dot's radius in canvas points */
static float cui__lg_radius(const cui__lg_sim *m, const float *weight, int i) {
    float w = weight && weight[i] > 0 ? weight[i] : (float)m->deg[i];
    return CUI_CLAMP(3.2f + 1.4f * sqrtf(w), 3.0f, 16.0f);
}
static float cui__lg_screen_radius(float rc, float z) { return fmaxf(1.8f, rc * z); }

static int cui__lg_hit(const cui__lg_state *s, const float *weight, cui_rect R, float mx, float my) {
    int best = -1;
    float bd = 1e30f;
    for (int i = 0; i < s->sim.n; i++) {
        float x = R.x + s->px + s->sim.x[i] * s->zoom, y = R.y + s->py + s->sim.y[i] * s->zoom;
        float r = cui__lg_screen_radius(cui__lg_radius(&s->sim, weight, i), s->zoom) + 4;
        float d = (mx - x) * (mx - x) + (my - y) * (my - y);
        if (d <= r * r && d < bd) { bd = d; best = i; }
    }
    return best;
}

static bool cui__lg_has_ci(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    for (; *hay; hay++) {
        const char *a = hay, *b = needle;
        while (*a && *b) {
            int ca = (unsigned char)*a, cb = (unsigned char)*b;
            if (ca >= 'A' && ca <= 'Z') ca += 32;
            if (cb >= 'A' && cb <= 'Z') cb += 32;
            if (ca != cb) break;
            a++; b++;
        }
        if (!*b) return true;
    }
    return false;
}

/* arrows: the nearest dot in that direction, a linked one first */
static int cui__lg_step(const cui__lg_state *s, int sel, float dx, float dy) {
    const cui__lg_sim *m = &s->sim;
    if (sel < 0 || sel >= m->n) return m->n > 0 ? (s->order ? s->order[0] : 0) : -1;
    for (int pass = 0; pass < 2; pass++) {
        int best = -1;
        float bd = 1e30f;
        for (int k = 0; k < (pass == 0 ? m->ne : m->n); k++) {
            int o = k;
            if (pass == 0) o = m->from[k] == sel ? m->to[k] : m->to[k] == sel ? m->from[k] : -1;
            if (o < 0 || o == sel) continue;
            float ex = m->x[o] - m->x[sel], ey = m->y[o] - m->y[sel];
            float along = ex * dx + ey * dy, across = fabsf(ex * dy - ey * dx);
            if (along <= 0 || across > along * 1.2f) continue;
            float d = along + across * 2;
            if (d < bd) { bd = d; best = o; }
        }
        if (best >= 0) return best;
    }
    return sel;
}

typedef struct {
    const cui__lg_state *s;
    const cui_tone *tone;
    const float *weight;
    const unsigned char *lit;          /* 1 hovered or selected, 2 linked to it */
    const unsigned char *match;        /* NULL: no filter */
    float px, py, zoom, label_zoom, radius;
    int hover, sel;
    bool empty;
    const char *empty_text;
    float focus;
} cui__lg_paint;

static void cui__paint_link_graph(cui_ctx *ui, cui_node *nd, void *data) {
    cui__lg_paint *p = data;
    const cui__lg_state *s = p->s;
    const cui__lg_sim *m = &s->sim;
    cui_rect r = nd->rect;
    float z = p->zoom, ox = r.x + p->px, oy = r.y + p->py;
    cui_push_clip(ui, cui__rect_inset(r, 1));
    bool any_lit = p->hover >= 0 || (p->sel >= 0 && p->sel < m->n);
    cui_color accent = cui__emphasis(ui), muted = CUI_C(ui, TEXT_MUTED);
    cui_color base_edge = cui_alpha(muted, 0.42f), dim_edge = cui_alpha(muted, 0.13f), lit_edge = cui_alpha(accent, 0.9f);
    float x1 = r.x + r.w, y1 = r.y + r.h;
    /* lines: lit ones last, so they sit on top */
    for (int pass = 0; pass < 2; pass++)
    for (int k = 0; k < m->ne; k++) {
        int a = m->from[k], b = m->to[k];
        bool lit = any_lit && ((p->lit[a] == 1 && p->lit[b]) || (p->lit[b] == 1 && p->lit[a]));
        if (lit != (pass == 1)) continue;
        cui_vec2 A = { ox + m->x[a] * z, oy + m->y[a] * z }, B = { ox + m->x[b] * z, oy + m->y[b] * z };
        if ((A.x < r.x && B.x < r.x) || (A.x > x1 && B.x > x1) || (A.y < r.y && B.y < r.y) || (A.y > y1 && B.y > y1)) continue;
        bool faded = p->match && (!p->match[a] || !p->match[b]);
        cui_color c = lit ? lit_edge : (any_lit || faded) ? dim_edge : base_edge;
        cui_draw_line(ui, A, B, lit ? 1.6f : 1.0f, c);
    }
    /* dots */
    cui_color plain = cui_mix(muted, CUI_C(ui, FOREGROUND), 0.3f);
    for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < m->n; i++) {
        bool on_top = p->lit[i] != 0;
        if (on_top != (pass == 1)) continue;
        float rr = cui__lg_screen_radius(cui__lg_radius(m, p->weight, i), z);
        float cx = ox + m->x[i] * z, cy = oy + m->y[i] * z;
        if (cx + rr < r.x || cx - rr > x1 || cy + rr < r.y || cy - rr > y1) continue;
        cui_color c = p->tone[i] ? cui__tone_color(ui, p->tone[i]) : plain;
        if (i == p->hover || i == p->sel) c = accent;
        float a = 1;
        if (p->match && !p->match[i]) a = 0.16f;
        else if (any_lit && !p->lit[i]) a = 0.3f;
        if (i == p->sel && i != p->hover) cui_draw_circle(ui, (cui_vec2){ cx, cy }, rr + 3, cui_alpha(accent, 0.22f * a));
        cui_draw_circle(ui, (cui_vec2){ cx, cy }, rr, cui_alpha(c, a));
    }
    /* labels: hubs first, then the rest while there is room; one never covers another. They fade in by zoom */
    float fs = cui__fs(ui, ui->theme.text_xs);
    float lh = cui__font_line_height(ui, CUI_FONT_BODY, fs);
    const float cell = 8;
    int gw = (int)(r.w / cell) + 2, gh = (int)(r.h / cell) + 2;
    unsigned char *occ = m->n ? cui__frame_alloc(ui, (size_t)gw * (size_t)gh) : NULL;
    if (occ) memset(occ, 0, (size_t)gw * (size_t)gh);
    for (int pass = 0; pass < 2 && occ; pass++)
    for (int k = 0; k < m->n; k++) {
        int i = s->order ? s->order[k] : k;
        bool lit = p->lit[i] != 0;
        if (lit != (pass == 0)) continue;                 /* lit labels claim their room first */
        if (p->match && !p->match[i]) continue;
        float rc = cui__lg_radius(m, p->weight, i);
        float a;
        if (lit) a = 1;
        else {
            float lz = p->label_zoom, eff = z * (1 + 0.25f * sqrtf((float)m->deg[i]));
            a = CUI_CLAMP((eff - 0.65f * lz) / (0.35f * lz), 0.0f, 1.0f);
            if (any_lit) a *= 0.35f;
        }
        if (a < 0.03f) continue;
        const char *label = cui__lg_label(s, i);
        if (!label[0]) continue;
        float tw = fminf(cui__text_width(ui, CUI_FONT_BODY, fs, label, -1, false), 180);
        float cx = ox + m->x[i] * z, cy = oy + m->y[i] * z + cui__lg_screen_radius(rc, z) + 3;
        float lx = cx - tw * 0.5f;
        if (lx + tw < r.x || lx > x1 || cy + lh < r.y || cy > y1) continue;
        int c0 = (int)floorf((lx - r.x) / cell), c1 = (int)floorf((lx + tw - r.x) / cell);
        int r0 = (int)floorf((cy - r.y) / cell), r1 = (int)floorf((cy + lh - r.y) / cell);
        c0 = CUI_CLAMP(c0, 0, gw - 1); c1 = CUI_CLAMP(c1, 0, gw - 1); r0 = CUI_CLAMP(r0, 0, gh - 1); r1 = CUI_CLAMP(r1, 0, gh - 1);
        bool free_room = true;
        for (int yy = r0; yy <= r1 && free_room; yy++)
            for (int xx = c0; xx <= c1; xx++) if (occ[yy * gw + xx]) { free_room = false; break; }
        if (!free_room && !(lit && (i == p->hover || i == p->sel))) continue;
        for (int yy = r0; yy <= r1; yy++) memset(occ + yy * gw + c0, 1, (size_t)(c1 - c0 + 1));
        cui_color tc = lit ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_SECONDARY);
        cui_draw_rect(ui, (cui_rect){ lx - 3, cy, tw + 6, lh }, CUI_CORNERS(4), cui_alpha(CUI_C(ui, BACKGROUND), 0.72f * a));   /* lines pass under, not through */
        cui__draw_text_ellipsis(ui, CUI_FONT_BODY, fs, lx, cy, tw + 1, cui_alpha(tc, a), label, -1, false);
    }
    if (p->empty) {
        const char *msg = p->empty_text ? p->empty_text : "Nothing to show";
        float tfs = cui__fs(ui, ui->theme.text_sm);
        float lw = cui__text_width(ui, CUI_FONT_BODY, tfs, msg, -1, false);
        cui__draw_text_line(ui, CUI_FONT_BODY, tfs, r.x + (r.w - lw) * 0.5f, r.y + r.h * 0.5f - 8, CUI_C(ui, TEXT_MUTED), msg, -1, false);
    }
    cui_pop_clip(ui);
    if (p->focus > 0.01f) cui__draw_focus_ring(ui, r, CUI_CORNERS(p->radius), p->focus);
}

static void cui__paint_lg_wheel(cui_ctx *ui, cui_node *n, void *data) { cui__paint_wheel_hit(ui, *(cui_id *)data, n->rect); }

#define CUI__LG_SALT 0x11A7u

cui_link_graph_result cui_link_graph_ex(cui_ctx *ui, const char *id_str, const cui_link_node *nodes, int node_count,
                                        const cui_graph_edge *edges, int edge_count, const cui_link_graph_opts *o) {
    cui_link_graph_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_link_graph_result res = { -1, -1, -1, false };
    if (!nodes || node_count < 0) node_count = 0;
    if (!edges || edge_count < 0) edge_count = 0;
    cui_id id = cui_make_id(ui, id_str), wid = id ^ 0x11A0u;
    cui__lg_state *s = cui_state(ui, id ^ CUI__LG_SALT, sizeof *s);
    cui__state_set_dtor(ui, id ^ CUI__LG_SALT, cui__lg_dtor);
    if (!s->init) { s->init = true; s->own_sel = -1; s->zoom = 1; s->fit = true; s->auto_fit = true; s->press_node = -1; }
    int *sel = o->selected ? o->selected : &s->own_sel;
    if (*sel >= node_count) *sel = -1;
    uint32_t key = cui__lg_key(nodes, node_count, edges, edge_count, o->start);
    if (key != s->key || s->sim.n != node_count || (node_count > 0 && !s->labels)) {
        cui__lg_rebuild(ui, s, nodes, node_count, edges, edge_count, o->start);
        s->key = key;
    }
    cui__lg_sim *m = &s->sim;
    size_t nn = (size_t)CUI_MAX(1, m->n);
    float *weight = cui__frame_alloc(ui, sizeof(float) * nn);
    cui_tone *tone = cui__frame_alloc(ui, sizeof(cui_tone) * nn);
    for (int i = 0; i < m->n; i++) { weight[i] = nodes[i].weight; tone[i] = nodes[i].tone; }
    bool has_rect = cui__has_prev_rect(ui, id);
    cui_rect R = cui__prev_rect(ui, id);
    if (!has_rect) ui->animating = true;   /* fit once the size is known */
    cui_interact bi = cui__interact(ui, id, CUI_IF_FOCUSABLE | CUI_IF_DRAG);
    if (has_rect) {
        if (ui->scroll_target == wid && (ui->scroll_dy != 0 || ui->scroll_dx != 0)) {
            if (ui->scroll_dx != 0 || (ui->mods & CUI_MOD_SHIFT)) s->px += (ui->scroll_dx != 0 ? ui->scroll_dx : ui->scroll_dy) * 40;
            else { cui_vec2 pt = cui__wheel_point(ui, wid); cui__lg_zoom_at(s, s->zoom * powf(1.12f, ui->scroll_dy), pt.x - R.x, pt.y - R.y); }
            ui->scroll_dx = ui->scroll_dy = 0;
            s->auto_fit = false;
        }
        if (bi.hovered && ui->mpressed[0] && s->mode == 0) {
            s->mode = 1; s->press_x = s->last_x = ui->mx; s->press_y = s->last_y = ui->my;
            s->press_node = cui__lg_hit(s, weight, R, ui->mx, ui->my);
        }
        if (s->mode == 1 && ui->mdown[0]) {
            float dx = ui->mx - s->press_x, dy = ui->my - s->press_y;
            if (dx * dx + dy * dy > CUI__LG_DRAG * CUI__LG_DRAG) {
                s->mode = s->press_node >= 0 ? 3 : 2;
                s->auto_fit = false;
            }
        }
        if (s->mode == 2) {
            s->px += ui->mx - s->last_x; s->py += ui->my - s->last_y;
            s->last_x = ui->mx; s->last_y = ui->my;
            cui__set_cursor(ui, CUI_CURSOR_MOVE);
        }
        if (s->mode == 3 && s->press_node >= 0 && s->press_node < m->n) {   /* the dot follows the pointer; the rest reacts */
            int i = s->press_node;
            m->fixed[i] = 1;
            m->x[i] = (ui->mx - R.x - s->px) / s->zoom; m->y[i] = (ui->my - R.y - s->py) / s->zoom;
            m->vx[i] = m->vy[i] = 0;
            s->alpha_target = 0.3f;
            if (s->alpha < 0.3f) s->alpha = 0.3f;
            cui__set_cursor(ui, CUI_CURSOR_MOVE);
        }
        if (s->mode && !ui->mdown[0]) {
            if (s->mode == 1) {
                *sel = s->press_node;
                if (s->press_node >= 0) { res.clicked = s->press_node; if (bi.double_clicked || ui->click_count >= 2) res.activated = s->press_node; }
            }
            if (s->mode == 3 && s->press_node >= 0 && s->press_node < m->n) m->fixed[s->press_node] = 0;
            s->alpha_target = 0;
            s->mode = 0;
        }
        if (bi.focused) {
            int to = *sel;
            if (cui_key_pressed(ui, CUI_KEY_RIGHT)) to = cui__lg_step(s, to, 1, 0);
            if (cui_key_pressed(ui, CUI_KEY_LEFT)) to = cui__lg_step(s, to, -1, 0);
            if (cui_key_pressed(ui, CUI_KEY_DOWN)) to = cui__lg_step(s, to, 0, 1);
            if (cui_key_pressed(ui, CUI_KEY_UP)) to = cui__lg_step(s, to, 0, -1);
            if (to != *sel && to >= 0) {
                *sel = to;
                float x = s->px + m->x[to] * s->zoom, y = s->py + m->y[to] * s->zoom;   /* keep it in view */
                if (x < 24) s->px += 24 - x;
                if (x > R.w - 24) s->px -= x - (R.w - 24);
                if (y < 24) s->py += 24 - y;
                if (y > R.h - 24) s->py -= y - (R.h - 24);
            }
            if (cui_key_pressed(ui, CUI_KEY_ENTER) && *sel >= 0) res.activated = *sel;
            if (cui_key_pressed(ui, CUI_KEY_EQUAL)) { cui__lg_zoom_at(s, s->zoom * 1.25f, R.w * 0.5f, R.h * 0.5f); s->auto_fit = false; }
            if (cui_key_pressed(ui, CUI_KEY_MINUS)) { cui__lg_zoom_at(s, s->zoom / 1.25f, R.w * 0.5f, R.h * 0.5f); s->auto_fit = false; }
            if (cui_key_pressed(ui, CUI_KEY_F) && !(ui->mods & CUI_MOD_PRIMARY)) cui__lg_fit(s, R);
            if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) *sel = -1;
            ui->kpressed[CUI_KEY_LEFT] = ui->kpressed[CUI_KEY_RIGHT] = ui->kpressed[CUI_KEY_UP] = ui->kpressed[CUI_KEY_DOWN] = 0;
        }
    }
    /* simulate: a few ticks a frame, fewer for big graphs, until it has cooled down */
    if (m->n > 0 && (s->alpha >= CUI__LG_ALPHA_MIN || s->alpha_target > 0)) {
        int ticks = CUI_CLAMP(16000 / (m->n + m->ne + 1), 1, 12);
        for (int t = 0; t < ticks; t++) {
            s->alpha += (s->alpha_target - s->alpha) * CUI__LG_ALPHA_DECAY;
            cui__lg_tick(m, s->alpha);
            if (s->alpha < CUI__LG_ALPHA_MIN && s->alpha_target <= 0) break;
        }
        if (s->alpha >= CUI__LG_ALPHA_MIN || s->alpha_target > 0) { ui->animating = true; res.settling = true; }
    }
    if (has_rect && R.w > 0 && (s->fit || (s->auto_fit && res.settling))) { cui__lg_fit(s, R); s->fit = false; }
    int hover = has_rect && bi.hovered && s->mode != 2 ? (s->mode == 3 ? s->press_node : cui__lg_hit(s, weight, R, ui->mx, ui->my)) : -1;
    res.hovered = hover;
    if (hover >= 0 && s->mode == 0) cui__set_cursor(ui, CUI_CURSOR_HAND);
    /* the panel */
    int en = cui__node_new(ui, id);
    cui_node *nd = &ui->nodes[en];
    nd->w = o->width.kind ? o->width : CUI_FILL;
    nd->h = o->height.kind ? o->height : CUI_PX(360);
    nd->bg = CUI_C(ui, BACKGROUND);
    if (!o->borderless) {
        nd->border = 1; nd->border_color = CUI_C(ui, BORDER);
        nd->radius = CUI_CORNERS(ui->theme.radius_panel);
    }
    nd->flags |= CUI_NF_CLIP;
    nd->direction = CUI_DIRECTION_LTR;
    cui__mark_interactive(ui, en, CUI_IF_FOCUSABLE | CUI_IF_DRAG);
    cui__lg_paint *p = cui__frame_alloc(ui, sizeof *p);
    memset(p, 0, sizeof *p);
    p->s = s; p->tone = tone; p->weight = weight;
    p->radius = o->borderless ? 0 : ui->theme.radius_panel;
    unsigned char *lit = cui__frame_alloc(ui, nn);
    memset(lit, 0, nn);
    int focus_node = hover >= 0 ? hover : *sel;
    if (focus_node >= 0 && focus_node < m->n) {
        lit[focus_node] = 1;
        for (int k = 0; k < m->ne; k++) {
            if (m->from[k] == focus_node && !lit[m->to[k]]) lit[m->to[k]] = 2;
            if (m->to[k] == focus_node && !lit[m->from[k]]) lit[m->from[k]] = 2;
        }
    }
    p->lit = lit;
    if (o->filter && o->filter[0]) {
        unsigned char *match = cui__frame_alloc(ui, nn);
        for (int i = 0; i < m->n; i++) match[i] = cui__lg_has_ci(cui__lg_label(s, i), o->filter);
        p->match = match;
    }
    p->px = s->px; p->py = s->py; p->zoom = s->zoom;
    p->label_zoom = o->label_zoom > 0 ? o->label_zoom : 1.0f;
    p->hover = hover; p->sel = *sel; p->empty = m->n == 0;
    p->empty_text = o->empty_text ? cui__frame_strdup(ui, o->empty_text, -1) : NULL;
    cui__tween(ui, &s->focus, bi.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    p->focus = s->focus;
    nd->paint = cui__paint_link_graph; nd->paint_data = p;
    cui__open(ui, en);
    int wheel = cui__node_new(ui, 0);
    ui->nodes[wheel].w = CUI_FILL; ui->nodes[wheel].h = CUI_FILL;
    ui->nodes[wheel].paint = cui__paint_lg_wheel;
    cui_id *wp = cui__frame_alloc(ui, sizeof *wp);
    *wp = wid;
    ui->nodes[wheel].paint_data = wp;
    cui__close(ui);
    ui->last_id = id;
    return res;
}

bool cui_link_graph_node_pos(cui_ctx *ui, const char *id_str, int node, cui_vec2 *out) {
    cui_id id = cui_make_id(ui, id_str);
    cui__lg_state *s = cui_state(ui, id ^ CUI__LG_SALT, sizeof *s);
    if (!s->init || node < 0 || node >= s->sim.n || !cui__has_prev_rect(ui, id)) return false;
    cui_rect R = cui__prev_rect(ui, id);
    if (out) { out->x = R.x + s->px + s->sim.x[node] * s->zoom; out->y = R.y + s->py + s->sim.y[node] * s->zoom; }
    return true;
}
