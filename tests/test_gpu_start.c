/* Exercise a real first-frame handoff on the isolated test desktop. */
#include "../src/platform/cui_platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static DWORD owner;
static int resets;
static void reset_images(cui_ctx *ui) {
    (void)ui;
    resets++;
    if (GetCurrentThreadId() != owner) resets = -100;
}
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
    d.gpu_reset = reset_images;
    if (!cui__app_short_queue(60, false) || cui__app_short_queue(144, false) ||
        !cui__app_short_queue(144, true) || cui__app_short_queue(0, false)) return 1;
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
    /* A one-frame burst of geometry must not keep a large mapped buffer. */
    if (ok && cui_app_frame_poll(app)) {
        for (int i=0; i<9000; ++i)
            cui_draw_image(ui, image, (cui_rect){0,0,100,90}, (cui_rect){0,0,1,1}, (cui_corners){0}, CUI_RGB(0xffffff));
        cui_app_present(app);
        size_t high = cui__d3d12_upload_capacity(app->gpu);
        for (int i=0; ok && i<100; ++i)
            ok = capture(app,image,red);
        size_t low = cui__d3d12_upload_capacity(app->gpu);
        printf("Upload capacity %zu -> %zu bytes\n", high, low);
        ok = ok && high >= 512 * 1024 && low < high;
    } else ok = false;
    /* Real flip-chain changes with a synthetic high-refresh/battery policy. */
    for (int i=0; ok && i<4; ++i) {
        cui__d3d12_queue(app->gpu, cui__app_short_queue(144, i%2 != 0));
        ok = capture(app,image,red);
    }
    HWND window = cui_app_native_window(app);
    HMONITOR initial = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    POINT other = {GetSystemMetrics(SM_XVIRTUALSCREEN)+GetSystemMetrics(SM_CXVIRTUALSCREEN)-2, 10};
    HMONITOR target = MonitorFromPoint(other, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {.cbSize = sizeof mi};
    if (ok && target != initial && GetMonitorInfoW(target, &mi)) {
        SetWindowPos(window, NULL, mi.rcWork.left+20, mi.rcWork.top+20, 0,0, SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOZORDER);
        ok = capture(app,image,red) && MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)==target;
        puts("Secondary monitor capture checked");
    }
    SendMessageW(window, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
    SendMessageW(window, WM_DISPLAYCHANGE, 32, 0);
    ok = ok && capture(app,image,red) && !app->display_changed && app->hz >= 24 && resets == 0;
    /* No OS or driver reset. Enter the exact lost state used by Present. */
    if (ok) {
        cui__d3d12_lose(app->gpu);
        ok = cui_app_frame_poll(app) && cui_app_is_software(app) && !cui_app_is_gpu(app) && resets==1;
        if (ok) {
            image = cui_image_create(ui,1,1,green);
            cui_app_present(app);
            ok = capture(app,image,green) && resets==1;
            cui_image_destroy(ui,image);
        }
    }
    cui_app_destroy(app);
    puts(ok ? "Software texture, gap, GPU updates and early close passed" : "GPU texture handoff failed");
    return ok ? 0 : 1;
}
