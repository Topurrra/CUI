/* Exercise a real first-frame handoff on the isolated test desktop. */
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static DWORD owner;
static int waits, wrong_thread;
static void observe(void *user, cui_probe_mark mark) {
    (void)user;
    if (GetCurrentThreadId() != owner) wrong_thread = 1;
    if (mark == CUI_PROBE_GPU_READY) waits++;
}

static bool capture(cui_app *app, cui_texture image, const unsigned char expected[4]) {
    if (!cui_app_frame_poll(app)) return false;
    cui_ctx *ui = cui_app_ui(app);
    cui_draw_image(ui, image, (cui_rect){0,0,100,90}, (cui_rect){0,0,1,1}, (cui_corners){0}, CUI_RGB(0xffffff));
    cui_text(ui, "GPU handoff", .size=12);
    cui_app_present(app);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    int w = dd->width_px, h = dd->height_px;
    if (w < 64 || h < 64) return false;
    unsigned char *buf = malloc((size_t)w*h*4);
    bool ok = buf && cui_app_screenshot(app, buf, w, h) && !memcmp(buf+4*(50*w+50), expected, 4);
    free(buf);
    return ok;
}

int main(void) {
    cui_app_desc d = {.title="GPU startup test", .width=240, .height=128, .renderer=CUI_RENDERER_GPU,
                      .low_latency_gpu=true, .retained_gpu=true, .async_gpu=true, .hidden=true};
    cui_app *app = cui_app_create(&d);
    if (!app) return 1;
    bool available = cui_app_is_gpu(app);
    cui_app_destroy(app);
    if (!available) return 77;
    d.hidden = false;
    app = cui_app_create(&d);
    if (!app) return 1;
    cui_app_destroy(app); /* close before a frame */
    app = cui_app_create(&d);
    if (!app || !cui_app_frame_poll(app)) return 1;
    cui_app_present(app);
    cui_app_destroy(app); /* close during device creation */

    owner = GetCurrentThreadId();
    cui_set_probe_with_gpu_status(observe, NULL);

    app = cui_app_create(&d);
    if (!app || !cui_app_is_software(app)) return 1;
    cui_ctx *ui = cui_app_ui(app);
    unsigned char red[4]={255,0,0,255}, green[4]={0,255,0,255};
    cui_texture hole=cui_image_create(ui,1,1,green);
    cui_texture image=cui_image_create(ui,1,1,red);
    cui_image_destroy(ui,hole);
    bool ok = image != 0;
    for (int i=0; ok && !cui_app_is_gpu(app) && i<500; ++i) {
        if (i == 1) cui_app_set_size(app, 320, 168);
        ok = capture(app,image,red);
        Sleep(3);
    }
    ok = ok && cui_app_is_gpu(app) && !cui_app_is_software(app);
    for (int i=0; ok && i<6; ++i) {
        unsigned char *color = i%2 ? red : green;
        cui_image_update(ui,image,0,0,1,1,color,4);
        ok = capture(app,image,color);
    }
    ok = ok && waits >= 2 && !wrong_thread;
    cui_set_probe(NULL, NULL);
    cui_image_destroy(ui,image);
    cui_app_destroy(app);
    puts(ok ? "Software texture, gap, GPU updates and early close passed" : "GPU texture handoff failed");
    return ok ? 0 : 1;
}
