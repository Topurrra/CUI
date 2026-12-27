/* Verify the fast paths against the general path and the CPU atlas. */
#include "../src/cui_internal.h"
#include <stdio.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "render work line %d: %s\n", __LINE__, #cond); return 1; } } while (0)
static unsigned char gpu[512 * 64];
static int updates, bytes;
static cui_texture create(void *user, int w, int h, cui_texture_format fmt, const void *src) { return 1; }
static void copy_region(void *user, cui_texture tex, int x, int y, int w, int h, const void *src, int stride) {
    for (int i = 0; i < h; ++i) memcpy(gpu + (y + i) * 512 + x, (const unsigned char *)src + i * stride, (size_t)w);
    updates++;
    bytes += w * h;
}
static void probe(void *user, cui_probe_mark mark) { (void)user; (void)mark; }
int main(void) {
    cui_ctx *ui = cui_create(NULL);
    CHECK(ui);
    const char *lines[] = { "AVATAR To.Wa", "a paragraph of body text", "A\nV", "A\xc3\xa9 V", "a\tb" };
    for (int i = 0; i < 5; ++i) {
        float ref = cui__text_width(ui, CUI_FONT_BODY, 15.25f, lines[i], -1, true);
        CHECK(ref > 0 && ref == cui__text_width(ui, CUI_FONT_BODY, 15.25f, lines[i], -1, false));
    }
    cui_destroy(ui);

    static unsigned char atlas[sizeof gpu];
    static cui_ctx ctx;
    ctx.renderer.texture_create = create;
    ctx.renderer.texture_update = copy_region;
    ctx.atlas_tex = 1;
    ctx.atlas_w = ctx.atlas_tex_w = 512;
    ctx.atlas_h = ctx.atlas_tex_h = 64;
    ctx.atlas = atlas;
    ctx.atlas_dirty = true;
    ctx.dirty_x0 = 1; ctx.dirty_y0 = 10; ctx.dirty_x1 = 501; ctx.dirty_y1 = 42;
    ctx.pack_y = 26; ctx.pack_x = 21;
    atlas[10 * 512 + 500] = 127; atlas[41 * 512 + 19] = 255;
    cui__fonts_upload(&ctx);
    CHECK(updates == 2 && bytes < 16000 && !memcmp(gpu, atlas, sizeof gpu));
    memset(atlas, 0, sizeof atlas);
    ctx.atlas_dirty = true;
    ctx.dirty_x0 = ctx.dirty_y0 = 0; ctx.dirty_x1 = 512; ctx.dirty_y1 = 64;
    cui__fonts_upload(&ctx);
    CHECK(updates == 3 && !memcmp(gpu, atlas, sizeof gpu));
    cui_set_probe_with_gpu_status(probe, NULL);
    CHECK(cui__probe_wait && cui__probe_status);
    cui_set_probe_with_gpu_wait(probe, NULL);
    CHECK(cui__probe_wait && !cui__probe_status);
    cui_set_probe_with_gpu_status(probe, NULL);
    cui_set_probe(probe, NULL);
    CHECK(!cui__probe_wait && !cui__probe_status);
    cui_set_probe(NULL, NULL);

    /* Two pixels with an Up-filtered second row, both with and without alpha. */
    static const unsigned char rgba[] = {
        137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,
        0,1,0,0,0,2,8,6,0,0,0,153,129,182,39,0,0,0,
        21,73,68,65,84,120,1,1,10,0,245,255,0,1,2,3,4,2,
        5,6,7,8,0,150,0,39,168,52,4,253,0,0,0,0,73,69,
        78,68,174,66,96,130
    };
    static const unsigned char rgb[] = {
        137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,
        0,1,0,0,0,2,8,2,0,0,0,22,227,33,112,0,0,0,
        19,73,68,65,84,120,1,1,8,0,247,255,0,1,2,3,2,5,
        6,7,0,84,0,27,184,82,69,180,0,0,0,0,73,69,78,68,
        174,66,96,130
    };
    int w = 0, h = 0;
    unsigned char *p = cui_image_decode(rgba, sizeof rgba, &w, &h);
#ifdef TEST_IMAGE_DECODE
    CHECK(p);
#endif
    if (p) {
        CHECK(w == 1 && h == 2 && !memcmp(p, "\1\2\3\4\6\10\12\14", 8));
        cui_image_decode_free(p);
        p = cui_image_decode(rgb, sizeof rgb, &w, &h);
        CHECK(p && !memcmp(p, "\1\2\3\377\6\10\12\377", 8));
        cui_image_decode_free(p);
        CHECK(!cui_image_decode(rgba, 32, &w, &h));
    }
    return 0;
}
