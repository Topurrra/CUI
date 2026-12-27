/* [Documentation](../docs/getting-started.md#8-screenshots-and-tests) */
#include <cui/cui_app.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** Checks that every pixel in the screenshot contains the drawn color. */
static bool is_solid_rgba(const unsigned char *pixels, size_t len, cui_color color) {
    for (size_t i = 0; i < len; i += 4) {
        if (pixels[i] != color.r || pixels[i + 1] != color.g ||
            pixels[i + 2] != color.b || pixels[i + 3] != color.a) return false;
    }
    return true;
}

/* Compare all pixels across both back buffers, including uncovered areas,
 * overlapping translucent geometry, identical frames and a change of topology. */
static bool retained_matches(cui_app *full) {
    cui_app *cached = cui_app_create(&(cui_app_desc){
        .title = "CUI retained", .width = 128, .height = 96, .hidden = true,
        .renderer = CUI_RENDERER_GPU, .low_latency_gpu = true, .retained_gpu = true
    });
    if (!cached) return false;
    bool ok = cui_app_is_gpu(cached);
    for (int frame = 0; ok && frame < 12; ++frame) {
        unsigned char *ref = NULL;
        int w = 0, h = 0;
        for (int i = 0; ok && i < 2; ++i) {
            cui_app *app = i ? cached : full;
            if (!cui_app_frame_poll(app)) { ok = false; break; }
            cui_ctx *ui = cui_app_ui(app);
            int pos = frame <= 3 ? frame : frame < 7 ? 3 : 10 - frame;
            cui_draw_rect(ui, (cui_rect){ pos * 16.f, 5, 36, 56 }, (cui_corners){0},
                          frame < 8 ? CUI_RGB(0x48A080) : CUI_RGB(0xC05128));
            cui_draw_rect(ui, (cui_rect){ 26, 17, 47, 46 }, (cui_corners){0},
                          (cui_color){ 25, 36, 183, 160 });
            if (frame == 9)
                cui_draw_rect(ui, (cui_rect){ 60, 40, 36, 45 }, (cui_corners){0}, CUI_RGB(0xFFFFFF));
            cui_app_present(app);
            const cui_draw_data *dd = cui_get_draw_data(ui);
            if (!i) { w = dd->width_px; h = dd->height_px; }
            if (w <= 0 || h <= 0 || w != dd->width_px || h != dd->height_px) { ok = false; break; }
            size_t len = (size_t)w * h * 4;
            unsigned char *buf = malloc(len);
            ok = buf && cui_app_screenshot(app, buf, w, h);
            if (i) {
                ok = ok && !memcmp(buf, ref, len);
                free(buf);
            } else ref = buf;
        }
        free(ref);
        if (!ok) fprintf(stderr, "retained capture failed at frame %d\n", frame);
    }
    cui_app_destroy(cached);
    return ok;
}

/** Captures the same static frame twice into one cleared buffer. */
int main(int argc, char **argv) {
    bool gpu = argc == 2 && !strcmp(argv[1], "--d3d12");
    const char *backend = gpu ? "D3D12" : "software";
    cui_app_set_sw_threads(NULL, 1);
    cui_app_set_sw_threads(NULL, 0);
#if !defined(_WIN32) && !defined(__APPLE__)
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) {
        puts("skip: screenshot test needs a display");
        return 77;
    }
#endif
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "CUI screenshot test", .width = 128, .height = 96, .hidden = true,
        .renderer = gpu ? CUI_RENDERER_GPU : CUI_RENDERER_SOFTWARE, .low_latency_gpu = gpu
    });
    if (!app) return 1;
    if (gpu && !cui_app_is_gpu(app)) {
        puts("skip: no Direct3D 12 device");
        cui_app_destroy(app);
        return 77;
    }
    if (!gpu && !cui_app_is_software(app)) {
        fprintf(stderr, "could not start a %s frame\n", backend);
        cui_app_destroy(app);
        return 1;
    }
    if (gpu && !retained_matches(app)) { cui_app_destroy(app); return 1; }
    cui_app_set_sw_threads(app, 0);
    cui_app_set_sw_threads(app, 1);
    cui_app_set_sw_threads(NULL, 2);
    /* The retained comparison leaves the window idle. Start the next frame without waiting for input. */
    if (!cui_app_frame_poll(app)) {
        fprintf(stderr, "could not start a %s frame\n", backend);
        cui_app_destroy(app);
        return 1;
    }

    cui_ctx *ui = cui_app_ui(app);
    cui_vec2 size = cui_viewport_size(ui);
    cui_color color = { 255, 0, 255, 255 };
    cui_draw_rect(ui, (cui_rect){ -2, -2, size.x + 4, size.y + 4 }, (cui_corners){ 0 }, color);
    cui_texture image = 0;
    if (gpu) {
        /* Force a backlog submission, then sample the first large image after
         * the CPU source is gone. Both later captures must see the same pixels. */
        size_t n = (size_t)2048 * 2048;
        cui_color *rgba = malloc(n * sizeof *rgba);
        color = (cui_color){ 0, 255, 0, 255 };
        if (rgba) {
            for (size_t i = 0; i < n; ++i) rgba[i] = color;
            image = cui_image_create(ui, 2048, 2048, rgba);
            cui_texture extra = cui_image_create(ui, 512, 512, rgba);
            free(rgba);
            if (extra) cui_image_destroy(ui, extra);
            if (!extra || !image) { cui_app_destroy(app); return 1; }
        } else {
            cui_app_destroy(app);
            return 1;
        }
        cui_draw_image(ui, image, (cui_rect){ -2, -2, size.x + 4, size.y + 4 },
                       (cui_rect){ 0, 0, 1, 1 }, (cui_corners){ 0 }, CUI_RGB(0xFFFFFF));
    }
    cui_app_quit(app);
    cui_app_frame(app);

    const cui_draw_data *dd = cui_get_draw_data(ui);
    int w = dd->width_px, h = dd->height_px;
    size_t len = w > 0 && h > 0 ? (size_t)w * h * 4 : 0;
    unsigned char *pixels = len ? calloc(len, 1) : NULL;
    bool first = pixels && cui_app_screenshot(app, pixels, w, h) && is_solid_rgba(pixels, len, color);
    bool second = false;
    if (first) {
        memset(pixels, 0, len);
        second = cui_app_screenshot(app, pixels, w, h) && is_solid_rgba(pixels, len, color);
    }
    printf("%s %s screenshot (%dx%d): first capture %s, capture after clearing buffer %s\n",
           cui_app_backend(app), backend, w, h, first ? "ok" : "FAILED", second ? "ok" : "FAILED");
    free(pixels);
    if (image) cui_image_destroy(ui, image);
    cui_app_destroy(app);
    return first && second ? 0 : 1;
}
