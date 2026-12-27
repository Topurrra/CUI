/* The shared app loop: renderer selection, frame pacing, event driven
 * sleeping and screenshots. Backends supply windows and events. */
#include "cui_platform.h"

static cui_app *cui__current_app;
/* A thread may keep one OpenGL context: the renderer's calls go to whichever context is current, and
 * nothing here makes the right one current before each. So the windows a thread makes after its first
 * GL window draw in software (see cui_app_frame_poll in cui_app.h). The thread that holds GL windows is
 * remembered while it has any; windows of other threads are not counted (a thread local would pull
 * emulated thread locals into every app on some toolchains: 70 KB). */
#ifdef _WIN32
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);
#define CUI__THREAD_ID() ((uintptr_t)GetCurrentThreadId())
#else
#include <pthread.h>
#define CUI__THREAD_ID() ((uintptr_t)pthread_self())
#endif
static uintptr_t cui__gl_thread;
static int cui__gl_apps;
static void cui__app_set_clip(void *user, const char *utf8);
static const char *cui__app_get_clip(void *user);

static bool cui__env_is(const char *name, const char *value) {
    const char *v = getenv(name);
    return v && strcmp(v, value) == 0;
}

/* The platform's GPU renderer (cui_gpu_*), in builds that have it */
#if defined(CUI_D3D12) && defined(_WIN32)
#define CUI__APP_GPU 1
#define CUI__APP_GPU_NAME "d3d12"
#elif defined(CUI_METAL) && defined(__APPLE__)
#define CUI__APP_GPU 1
#define CUI__APP_GPU_NAME "metal"
#elif defined(CUI_VULKAN) && defined(__linux__)
#define CUI__APP_GPU 1
#define CUI__APP_GPU_NAME "vulkan"
#else
#define CUI__APP_GPU 0
#endif

#if CUI__APP_GPU && defined(__linux__)
/* The X11 or Wayland backend's window as cui_gpu_create takes it, with its current size; the
 * other Linux backends (GLFW, SDL) do not have one. */
extern cui_x11_window *cui__plat_x11_window(cui_app *app) __attribute__((weak));
/* The Wayland backend's: false when a frame must not be drawn now (the window is hidden, and a
 * presentation would wait for it without end, or the window took another size than w by h). */
extern bool cui__plat_gpu_frame(cui_app *app, int width, int height) __attribute__((weak));
#endif

#if defined(CUI_D3D12) && defined(_WIN32)
bool cui__app_short_queue(double hz, bool battery) {
    return battery || (hz >= 24 && hz <= 120);
}

static bool cui__app_queue_policy(cui_app *app, double hz) {
    if (cui__env_is("CUI_D3D12_LATENCY", "1")) return true;
    if (cui__env_is("CUI_D3D12_LATENCY", "2")) return false;
    return app->desc.low_latency_gpu && cui__app_short_queue(hz, cui__plat_on_battery());
}
#endif

static void cui__app_make_software(cui_app *app) {
    if (!app->sw) app->sw = cui_sw_create();
    cui_sw_set_incremental(app->sw, true);   /* only what changed is drawn again */
    app->software = true;
    cui_renderer_iface iface = cui_sw_iface(app->sw);
    cui_set_renderer(app->ui, &iface);
}

/* OpenGL that was being set up on another thread is ready: from the next frame on it draws.
 * The textures made so far move to it under the same handles. False while it is not ready. */
static bool cui__app_take_gl(cui_app *app, bool wait) {
    cui_gl_renderer *gl = NULL;
    if (!cui__plat_gl_end_async(app, wait, !app->desc.no_vsync, &gl)) return false;
    app->gl_starting = false;
    if (!gl) return true;   /* no usable OpenGL: software goes on */
    cui_renderer_iface iface = cui_gl_iface(gl);
    cui__sw_move_textures(app->sw, &iface);
    app->ui->renderer = iface;   /* not cui_set_renderer: that would drop the atlas the handles point to */
    app->gl = gl;
    app->software = false;
    cui_sw_destroy(app->sw);
    app->sw = NULL;
    free(app->sw_pixels);
    app->sw_pixels = NULL;
    app->sw_w = app->sw_h = 0;
    app->pace_frames = app->pace_fast = 0;
    cui_request_redraw(app->ui);
    return true;
}

/* An app that could not be made: the OpenGL thread is waited for and its work dropped. */
static void cui__app_drop_gl_start(cui_app *app) {
    cui_gl_renderer *gl = NULL;
    if (app->gl_starting && cui__plat_gl_end_async(app, true, false, &gl)) cui_gl_destroy(gl);
    app->gl_starting = false;
}

/* Complete a startup between frames so no draw list changes renderers
 * halfway through. On allocation or device failure the software copy stays. */
static void cui__app_take_gpu(cui_app *app, bool close) {
#if defined(CUI_D3D12) && defined(_WIN32)
    if (!app->gpu_start || app->gpu_exchange) return;
    app->gpu_exchange = true;
    bool ready = cui__d3d12_end(app->gpu_start, close ? NULL : app->sw, &app->gpu);
    app->gpu_exchange = false;
    if (!ready) return;
    app->gpu_start = NULL;
    if (!app->gpu) return;
    app->ui->renderer = cui_gpu_iface(app->gpu);
    app->software = false;
    cui_sw_destroy(app->sw);
    app->sw = NULL;
    if (app->release_surface) app->release_surface(app);
    free(app->sw_pixels);
    app->sw_pixels = NULL;
    app->sw_w = app->sw_h = 0;
    app->pace_frames = app->pace_fast = 0;
    cui_request_redraw(app->ui);
#else
    (void)app; (void)close;
#endif
}

static bool cui__app_known_backdrop(cui_window_backdrop role) {
    return role >= CUI_BACKDROP_NONE && role <= CUI_BACKDROP_POPOVER;
}

static cui_app *cui__app_create(const cui_app_desc *desc, cui_window_backdrop backdrop, uint8_t opacity, bool opt_in) {
    cui_app *app = calloc(1, sizeof *app);
    if (!app) return NULL;
    if (desc) app->desc = *desc;
    app->backdrop.opt_in = opt_in && cui__app_known_backdrop(backdrop);
    app->backdrop.initial = cui__app_known_backdrop(backdrop) ? backdrop : CUI_BACKDROP_NONE;
    app->backdrop.opacity = opacity;
    cui_app_desc *d = &app->desc;
    if (!d->title) d->title = "CUI";
    snprintf(app->title, sizeof app->title, "%s", d->title);
    d->title = app->title;
    if (d->app_id && !d->app_id[0]) d->app_id = NULL;
    if (d->width <= 0) d->width = 1080;
    if (d->height <= 0) d->height = 720;
    if (d->min_width <= 0) d->min_width = 360;
    if (d->min_height <= 0) d->min_height = 280;
    if (d->placement) {
        /* backends read the size from width and height, and only a maximized state at opening */
        app->placement = *d->placement;
        d->placement = &app->placement;
        cui_window_placement *p = &app->placement;
        if (p->width > 0) d->width = p->width;
        if (p->height > 0) d->height = p->height;
        if (d->width < d->min_width) d->width = d->min_width;
        if (d->height < d->min_height) d->height = d->min_height;
        p->width = d->width;
        p->height = d->height;
        if (p->state != CUI_WINDOW_MAXIMIZED) p->state = CUI_WINDOW_NORMAL;
    } else if (d->has_pos || d->start_maximized) {
        /* x, y, has_pos and start_maximized are a placement at width x height, so every backend
         * opens a window in place or maximized the one way */
        cui_window_placement *p = &app->placement;
        p->width = d->width;
        p->height = d->height;
        d->placement = p;
    }
    if (d->placement) {
        cui_window_placement *p = &app->placement;
        if (d->has_pos && !p->has_position) { p->x = d->x; p->y = d->y; p->has_position = true; }
        if (d->start_maximized) p->state = CUI_WINDOW_MAXIMIZED;
        if (d->fixed_size) p->state = CUI_WINDOW_NORMAL;
    }
    cui_theme_mode mode = d->theme;
    if (d->follow_system_theme) {
        int dark = cui__plat_system_dark();
        if (dark >= 0) mode = dark ? CUI_THEME_DARK : CUI_THEME_LIGHT;
    }
    /* CUI_THEME=dark|light and CUI_ACCENT=<name> override the app's choice
     * (handy for screenshots and for trying an app in the other theme) */
    if (cui__env_is("CUI_THEME", "dark")) mode = CUI_THEME_DARK;
    if (cui__env_is("CUI_THEME", "light")) mode = CUI_THEME_LIGHT;
    static const char *accents[CUI_ACCENT_COUNT] = { "neutral", "violet", "blue", "green", "amber", "orange", "coral", "rose" };
    for (int i = 0; i < CUI_ACCENT_COUNT; i++)
        if (cui__env_is("CUI_ACCENT", accents[i])) d->accent = (cui_accent)i;
    if (cui__env_is("CUI_DARK", "black")) d->dark_style = CUI_DARK_BLACK;
    if (cui__env_is("CUI_DARK", "gray")) d->dark_style = CUI_DARK_GRAY;
    d->theme = mode;
    /* Auto: OpenGL is set up on another thread while the first pictures are drawn in software,
     * so the window shows without waiting for the driver. Tests and screenshots, and an app or
     * user that asks for a renderer, get it from the first frame. */
    bool want_gl = d->renderer != CUI_RENDERER_SOFTWARE && !cui__env_is("CUI_RENDERER", "software");
    if (want_gl && cui__gl_apps > 0 && cui__gl_thread == CUI__THREAD_ID()) {   /* this thread already has a GL window */
        if (d->renderer == CUI_RENDERER_OPENGL) fprintf(stderr, "cui: one OpenGL window per thread, using the software renderer\n");
        want_gl = false;
    }
    if (want_gl && (cui__gl_apps == 0 || cui__gl_thread == CUI__THREAD_ID())) {
        cui__gl_thread = CUI__THREAD_ID();
        app->gl_counted = true;
        cui__gl_apps++;
    }
    if (want_gl && !app->backdrop.opt_in && d->renderer == CUI_RENDERER_AUTO && !getenv("CUI_RENDERER") && !getenv("CUI_SCREENSHOT") && !d->hidden)
        app->gl_starting = cui__plat_gl_begin_async(app);
    cui_ctx_desc cd;
    memset(&cd, 0, sizeof cd);
    cd.theme = mode;
    cd.accent = d->accent;
    cd.dark_style = d->dark_style;
    cd.load_system_cjk = d->load_system_cjk;
    app->ui = cui_create(&cd);
    if (!app->ui) { cui__app_drop_gl_start(app); if (app->gl_counted) cui__gl_apps--; free(app); return NULL; }
    if (!cui__plat_init(app)) {
        cui__app_drop_gl_start(app);
        if (app->gl_counted) cui__gl_apps--;
        fprintf(stderr, "cui: could not create a window (%s backend)\n", cui__plat_name());
        cui_destroy(app->ui);
        free(app);
        return NULL;
    }
#if CUI__APP_GPU
    /* the platform's GPU renderer (Direct3D 12, Vulkan or Metal), when asked for:
     * CUI_RENDERER_GPU, or CUI_RENDERER=gpu or its name (d3d12, vulkan, metal) */
    if (d->renderer == CUI_RENDERER_GPU || cui__env_is("CUI_RENDERER", "gpu") || cui__env_is("CUI_RENDERER", CUI__APP_GPU_NAME)) {
#if defined(__linux__)
        void *gpu_window = cui__plat_x11_window ? cui__plat_x11_window(app) : NULL;   /* only the X11 and Wayland backends lend their window */
#else
        void *gpu_window = cui__plat_native(app);
#endif
        const char *plat = cui__plat_name();
        if (gpu_window && (!strcmp(plat, "win32") || !strcmp(plat, "cocoa") || !strcmp(plat, "x11") || !strcmp(plat, "wayland")))
        {
#if defined(CUI_D3D12) && defined(_WIN32)
            /* Leave headroom on high-refresh displays. The explicit override
             * also lets an app compare both queues on the same monitor. */
            double hz = d->low_latency_gpu ? cui__plat_refresh_hz(app) : 0;
            bool quick = cui__app_queue_policy(app, hz);
            if (d->async_gpu && !d->hidden && !app->backdrop.opt_in && !getenv("CUI_SCREENSHOT"))
                app->gpu_start = cui__d3d12_begin(gpu_window, !d->no_vsync, quick, d->retained_gpu);
            if (!app->gpu_start) {
                app->gpu = cui_gpu_create_d3d12_ex(gpu_window, !d->no_vsync, quick, d->retained_gpu);
                if (!app->gpu && d->retained_gpu)
                    app->gpu = cui_gpu_create_d3d12(gpu_window, !d->no_vsync, quick);
            }
#else
            app->gpu = cui_gpu_create(gpu_window, !d->no_vsync);
#endif
        }
        if (!app->gpu && !app->gpu_start) fprintf(stderr, "cui: the %s renderer is unavailable\n", CUI__APP_GPU_NAME);
    }
#endif
#if CUI__APP_GPU
    if (app->gpu || app->gpu_start) want_gl = false;
#endif
    if (app->backdrop.software_presenter) {   /* a composition window presents software frames only */
        want_gl = false;
        cui__app_drop_gl_start(app);
    }
    if (!app->gl_starting && want_gl && cui__plat_gl_create(app, !d->no_vsync)) {
        app->gl = cui_gl_create(cui__plat_gl_proc);
        /* OpenGL drawn on the CPU (a virtual machine, a remote session) costs several times
         * what the software renderer does, as that one redraws only what changed. Where the
         * window can take a software picture as well, Auto goes software. */
        bool can_switch = !strcmp(cui__plat_name(), "x11") || !strcmp(cui__plat_name(), "wayland") || !strcmp(cui__plat_name(), "win32");
        if (app->gl && cui_gl_is_software(app->gl) && d->renderer == CUI_RENDERER_AUTO && can_switch && !cui__env_is("CUI_RENDERER", "opengl")) {
            cui_gl_destroy(app->gl);
            app->gl = NULL;
            cui__plat_gl_release(app);
        }
    }
#if CUI__APP_GPU
    if (app->gpu) {
        cui_renderer_iface iface = cui_gpu_iface(app->gpu);
        cui_set_renderer(app->ui, &iface);
    } else
#endif
    if (app->gl) {
        cui_renderer_iface iface = cui_gl_iface(app->gl);
        cui_set_renderer(app->ui, &iface);
    } else {
        if (d->renderer == CUI_RENDERER_OPENGL) fprintf(stderr, "cui: OpenGL unavailable, using the software renderer\n");
        cui__app_make_software(app);
        if (app->gpu_start && app->sw) cui_sw_set_threads(app->sw, 1);
    }
    /* Apply before showing the window, now that the backend knows the renderer. */
    (void)cui_app_set_backdrop(app, app->backdrop.initial);
    cui_platform_iface pi;
    memset(&pi, 0, sizeof pi);
    pi.user = app;
    /* merge the missing clipboard callbacks into any callbacks the app
     * already installed via cui_set_platform, rather than replacing them */
    cui_ctx *ui = app->ui;
    if (!ui->platform.set_clipboard) { pi.set_clipboard = cui__app_set_clip; pi.get_clipboard = cui__app_get_clip; }
    else { pi.set_clipboard = ui->platform.set_clipboard; pi.get_clipboard = ui->platform.get_clipboard; }
    if (ui->platform.set_cursor) pi.set_cursor = ui->platform.set_cursor;
    if (ui->platform.set_text_input_rect) pi.set_text_input_rect = ui->platform.set_text_input_rect;
    if (ui->platform.draw_emoji) pi.draw_emoji = ui->platform.draw_emoji;
    if (ui->platform.window_frame) pi.window_frame = ui->platform.window_frame;
    if (ui->platform.window_button) pi.window_button = ui->platform.window_button;
    cui_set_platform(ui, &pi);
    if (d->follow_system_caret) cui_set_caret_blink(ui, cui_system_caret_blink());   /* the caret rests as the system's does */
    app->running = true;
    app->last_time = cui__plat_now();
    app->screenshot_path = getenv("CUI_SCREENSHOT");
    if (app->screenshot_path) {
        const char *f = getenv("CUI_SCREENSHOT_FRAMES");
        app->screenshot_frames = f ? atoi(f) : 90;
        d->continuous = true;
    }
    if (!d->hidden) cui__plat_show(app);
    cui__current_app = app;
    return app;
}

cui_app *cui_app_create(const cui_app_desc *desc) {
    return cui__app_create(desc, CUI_BACKDROP_NONE, 0, false);
}

cui_app *cui_app_create_with_backdrop(const cui_app_desc *desc, cui_window_backdrop backdrop, uint8_t opacity) {
    return cui__app_create(desc, backdrop, opacity, true);
}

void cui_app_destroy(cui_app *app) {
    if (!app) return;
    if (cui__current_app == app) cui__current_app = NULL;
    if (app->in_frame) { cui_end_frame(app->ui); app->in_frame = false; }
    if (app->gpu_start) cui__app_take_gpu(app, true);
    if (app->gl_starting) cui__app_take_gl(app, true);   /* then the thread is done and the context is this thread's */
    /* release textures while the GL context still exists */
    cui_set_renderer(app->ui, NULL);
    if (app->gl) cui_gl_destroy(app->gl);
    app->gl = NULL;
#if CUI__APP_GPU
    if (app->gpu) cui_gpu_destroy(app->gpu);   /* its textures went with cui_set_renderer above */
    app->gpu = NULL;
#endif
    /* close the window before the UI context goes away: the OS may still
     * deliver focus and size messages while the window is destroyed */
    cui__plat_shutdown(app);
    if (app->sw) cui_sw_destroy(app->sw);
    free(app->sw_pixels);
    cui_destroy(app->ui);
    free(app->clipboard);
    if (app->gl_counted) cui__gl_apps--;
    free(app);
}

/* NULL means the app that is running: a cui_app_run callback has no other way to name it */
static cui_app *cui__app_or_current(cui_app *app) { return app ? app : cui__current_app; }

cui_ctx *cui_app_ui(cui_app *app) { app = cui__app_or_current(app); return app ? app->ui : NULL; }
/* A worker cannot safely read cui__current_app, even to resolve NULL. */
void cui_app_wake(cui_app *app) { if (app && cui__app_wake_claim(app)) cui__plat_wake(app); }
void cui_app_quit(cui_app *app) { app = cui__app_or_current(app); if (app) app->running = false; }

/** Turns close interception on or off; off drops a pending request. */
void cui_app_set_intercept_close(cui_app *app, bool intercept) {
    app = cui__app_or_current(app);
    if (!app) return;
    app->intercept_close = intercept;
    if (!intercept) app->close_requested = false;
}

/** Returns and clears the close request that interception kept. */
bool cui_app_close_requested(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return false;
    bool requested = app->close_requested;
    app->close_requested = false;
    return requested;
}

/** The one place a backend's close request goes: it ends the loop, or with interception
 * sets the flag and draws a frame so the app sees it. */
void cui__app_request_close(cui_app *app) {
    if (!app->intercept_close) { app->running = false; return; }
    app->close_requested = true;
    cui_request_redraw(app->ui);
}
bool cui_app_is_gpu(cui_app *app) { app = cui__app_or_current(app); return app && app->gpu; }
bool cui_app_is_software(cui_app *app) { app = cui__app_or_current(app); return app && app->software; }
void cui_app_set_sw_threads(cui_app *app, int threads) {
    app = cui__app_or_current(app);
    if (app && app->sw) cui_sw_set_threads(app->sw, threads);
}
void *cui_app_native_window(cui_app *app) { app = cui__app_or_current(app); return app ? cui__plat_native(app) : NULL; }
void *cui_app_native_display(cui_app *app) { app = cui__app_or_current(app); return app ? cui__plat_native_display(app) : NULL; }
const char *cui_app_backend(cui_app *app) { (void)app; return cui__plat_name(); }
bool cui_app_has_custom_titlebar(cui_app *app) { app = cui__app_or_current(app); return app && cui__plat_window_op(app, 4); }
void cui_app_drag_window(cui_app *app) { app = cui__app_or_current(app); if (app) cui__plat_window_op(app, 2); }

void cui_app_set_title(cui_app *app, const char *title) {
    app = cui__app_or_current(app);
    if (!app) return;
    snprintf(app->title, sizeof app->title, "%s", title ? title : "");
    cui__plat_set_title(app, app->title);
    app->force_present = true;   /* a layered title bar is part of the presented frame */
    cui_request_redraw(app->ui);
}

bool cui_app_custom_title_bar(cui_app *app) {
    app = cui__app_or_current(app);
    return app && app->title_bar;
}

bool cui_app_set_custom_title_bar(cui_app *app, bool custom) {
    app = cui__app_or_current(app);
    if (!app || !app->set_custom_title_bar || !app->set_custom_title_bar(app, custom)) return false;
    app->force_present = true;
    cui_request_redraw(app->ui);
    return true;
}

void cui__app_set_applied_backdrop(cui_app *app, cui_window_backdrop role) {
    app->backdrop.active = role;
    app->force_present = true;   /* even a failed switch can change native presentation state */
    cui_request_redraw(app->ui);
}

bool cui_app_set_backdrop(cui_app *app, cui_window_backdrop backdrop) {
    app = cui__app_or_current(app);
    if (!app || !cui__app_known_backdrop(backdrop)) return false;
    if (backdrop == app->backdrop.active && app->backdrop.pending == CUI_BACKDROP_NONE) return true;
    if (!app->backdrop.apply) return false;   /* an opaque-only backend starts and stays at NONE */
    app->backdrop.pending = CUI_BACKDROP_NONE;
    cui_window_backdrop applied = app->backdrop.apply(app, backdrop);
    cui__app_set_applied_backdrop(app, applied);
    return applied == backdrop;
}

cui_window_backdrop cui_app_backdrop(cui_app *app) {
    app = cui__app_or_current(app);
    return app ? app->backdrop.active : CUI_BACKDROP_NONE;
}

void cui_app_set_backdrop_opacity(cui_app *app, uint8_t opacity) {
    app = cui__app_or_current(app);
    if (!app || app->backdrop.opacity == opacity) return;
    app->backdrop.opacity = opacity;
    if (app->backdrop.active == CUI_BACKDROP_TRANSLUCENT) cui_request_redraw(app->ui);
}

uint8_t cui_app_backdrop_opacity(cui_app *app) {
    app = cui__app_or_current(app);
    return app ? app->backdrop.opacity : 0;
}

/* A fullscreen window has its display's size and place, so resizing, moving and maximizing it do
 * nothing, on every backend alike. */
void cui_app_set_size(cui_app *app, int w, int h) {
    app = cui__app_or_current(app);
    if (app && !cui__plat_is_fullscreen(app)) cui__plat_set_size(app, w, h);
}
bool cui_app_position(cui_app *app, int *x, int *y) {
    int px = 0, py = 0;
    app = cui__app_or_current(app);
    bool ok = app && cui__plat_position(app, &px, &py);
    if (x) *x = ok ? px : 0;
    if (y) *y = ok ? py : 0;
    return ok;
}

void cui_app_follow_system_theme(cui_app *app, bool follow) {
    app = cui__app_or_current(app);
    if (!app) return;
    app->desc.follow_system_theme = follow;    /* the backends read it when the OS setting changes */
    if (!follow) return;
    int dark = cui__plat_system_dark();
    if (dark >= 0) cui_set_theme(app->ui, dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
}

cui_vec2 cui_app_size(cui_app *app) {
    float w, h, s;
    int fw, fh;
    app = cui__app_or_current(app);
    if (!app) { cui_vec2 none = { 0, 0 }; return none; }
    cui__plat_metrics(app, &w, &h, &s, &fw, &fh);
    cui_vec2 v = { w, h };
    return v;
}

static void cui__app_set_clip(void *user, const char *utf8) { cui__app_set_clipboard_cache(user, utf8); }
static const char *cui__app_get_clip(void *user) { cui_app *app = user; return app->clipboard; }

void cui__app_set_clipboard_cache(cui_app *app, const char *utf8) {
    free(app->clipboard);
    app->clipboard = NULL;
    if (!utf8) return;
    size_t n = strlen(utf8);
    app->clipboard = malloc(n + 1);
    if (app->clipboard) memcpy(app->clipboard, utf8, n + 1);
}

/* What the renderers draw: the backdrop decides the alpha of the background, and without one it
 * stays opaque whatever alpha the theme's background has, as before backdrops. The software and
 * OpenGL renderers clear premultiplied, so 255 draws the theme's color unchanged. */
static cui_draw_data cui__app_draw_data(const cui_app *app) {
    cui_draw_data frame = *cui_get_draw_data(app->ui);
    cui_window_backdrop role = app->backdrop.active;
    frame.clear_color.a = role == CUI_BACKDROP_NONE ? 255 : role == CUI_BACKDROP_TRANSLUCENT ? app->backdrop.opacity : 0;
    return frame;
}

void cui__app_render(cui_app *app) {
    if (app->in_frame) {
        cui_end_frame(app->ui);
        app->in_frame = false;
    }
    if (app->discard_frame) return;
    cui_draw_data frame = cui__app_draw_data(app);
    const cui_draw_data *dd = &frame;
    int w = dd->width_px, h = dd->height_px;
    if (w <= 0 || h <= 0) return;
    CUI__PROBE(CUI_PROBE_RENDER);
#if CUI__APP_GPU
    if (app->gpu) {
#if defined(__linux__)
        cui__plat_x11_window(app);   /* the renderer reads the window's size from it */
        if (!cui__plat_gpu_frame || cui__plat_gpu_frame(app, w, h))
#endif
#if defined(CUI_D3D12) && defined(_WIN32)
        app->gpu_exchange = cui__d3d12_warming(app->gpu);
        cui_gpu_render(app->gpu, dd);
        app->gpu_exchange = false;
        if (cui__d3d12_warming(app->gpu) || (app->desc.gpu_reset && cui__d3d12_lost(app->gpu)))
            cui_request_redraw(app->ui);
#else
        cui_gpu_render(app->gpu, dd);
#endif
        app->force_present = false;
    } else
#endif
    if (app->gl) {
        cui_gl_render(app->gl, dd, true);
        CUI__PROBE(CUI_PROBE_PRESENT);
        cui__plat_gl_swap(app);
        app->force_present = false;
    } else {
        int sw_stride = w * 4;
        void *target = app->sw_surface ? app->sw_surface(app, w, h, &sw_stride) : NULL;
        if (target) {
            if (app->sw_pixels) {
                free(app->sw_pixels);
                app->sw_pixels = NULL;
                app->sw_w = app->sw_h = 0;
            }
        } else {
            if (w != app->sw_w || h != app->sw_h) {
                free(app->sw_pixels);
                app->sw_pixels = malloc((size_t)w * (size_t)h * 4);
                app->sw_w = w; app->sw_h = h;
            }
            if (!app->sw_pixels) return;
            target = app->sw_pixels;
            sw_stride = w * 4;
        }
        cui_sw_render(app->sw, dd, target, w, h, sw_stride, CUI_SW_BGRA);
        CUI__PROBE(CUI_PROBE_PRESENT);
        int dx, dy, dw, dh;
        bool changed = cui_sw_last_damage(app->sw, &dx, &dy, &dw, &dh);
        if (app->force_part && !app->force_present) {
            /* only a part was exposed: it and what changed, as one rectangle */
            int x0 = CUI_MAX(0, app->force_rect[0]), y0 = CUI_MAX(0, app->force_rect[1]);
            int x1 = CUI_MIN(w, app->force_rect[2]), y1 = CUI_MIN(h, app->force_rect[3]);
            if (changed) { x0 = CUI_MIN(x0, dx); y0 = CUI_MIN(y0, dy); x1 = CUI_MAX(x1, dx + dw); y1 = CUI_MAX(y1, dy + dh); }
            if (x0 < x1 && y0 < y1) { changed = true; dx = x0; dy = y0; dw = x1 - x0; dh = y1 - y0; }
        }
        bool full = app->force_present || !app->presented_once;
        app->force_present = false;   /* the presenter can request a retry on the next redraw */
        app->force_part = false;
        if (full || (changed && !cui__plat_present_part(app, target, w, h, sw_stride, dx, dy, dw, dh))) {
            cui__plat_present(app, target, w, h, sw_stride);
            app->presents_full++;
        } else if (changed) {
            app->presents_part++;
        }
    }
#if defined(CUI_D3D12) && defined(_WIN32)
    if (!app->presented_once && app->gpu_start) cui__d3d12_launch(app->gpu_start);
#endif
    app->presented_once = true;
    app->last_present = cui__plat_now();
    CUI__PROBE(CUI_PROBE_DONE);
}

/* A live resize can draw inside the wait, before the loop can read the worker's result. */
static void cui__app_begin(cui_app *app) {
    if (!app->in_live_resize) cui__app_wake_reset(app);
#if defined(CUI_D3D12) && defined(_WIN32)
    if (app->display_changed && !app->gpu_start && !app->gpu_exchange) {
        app->display_changed = false;
        app->pace_frames = app->pace_fast = 0;
        app->vsync_off = false;
        double hz = cui__plat_refresh_hz(app);
        app->hz = hz >= 24 && hz <= 1000 ? hz : 60;
        app->hz_checked = cui__plat_now();
        if (app->gpu) cui__d3d12_queue(app->gpu, cui__app_queue_policy(app, hz));
    }
#endif
#if defined(CUI_D3D12) && defined(_WIN32)
    /* Never replay a draw list with handles from another renderer. */
    if (app->gpu && app->desc.gpu_reset && cui__d3d12_lost(app->gpu)) {
        app->sw = cui_sw_create();
        if (app->sw) {
            app->gpu_exchange = true;
            cui__app_make_software(app);
            cui_gpu_destroy(app->gpu);
            app->gpu = NULL;
            app->ui->image_epoch++;
            app->gpu_exchange = false;
            app->force_present = true;
            app->desc.gpu_reset(app->ui);
        }
    }
#endif
    float w, h, s;
    int fw, fh;
    cui__plat_metrics(app, &w, &h, &s, &fw, &fh);
    cui_set_viewport(app->ui, w, h, s);
    double now = cui__plat_now();
    float dt = (float)(now - app->last_time);
    app->last_time = now;
    if (dt <= 0) dt = 1.0f / 120.0f;
    cui_begin_frame(app->ui, dt);
    app->discard_frame = false;
    app->in_frame = true;
    app->woken = false;
}

/* Presents the frame that was drawn (and takes the screenshot a test asked for). */
static void cui__app_finish(cui_app *app) {
    if (!app->in_frame) return;
    cui__app_render(app);
    app->idle_since = cui__plat_now();
    if (app->unpace_s > 0 && app->ui->typed_seq != app->typed_seen) {   /* this frame took typing (cui_app_unpace_answers) */
        app->typed_seen = app->ui->typed_seq;
        app->typed_at = app->idle_since;
    }
    app->wake_seen = -2;   /* the timers of the frame just drawn count from now */
    if (!app->discard_frame && app->screenshot_path && ++app->frames >= app->screenshot_frames) {
        const cui_draw_data *dd = cui_get_draw_data(app->ui);
        int w = dd->width_px, h = dd->height_px;
        unsigned char *px = malloc((size_t)w * (size_t)h * 4);
        if (px && cui_app_screenshot(app, px, w, h)) {
            bool ok = cui_write_png(app->screenshot_path, px, w, h, w * 4);
            fprintf(stderr, "cui: %s %s\n", ok ? "saved" : "could not save", app->screenshot_path);
        }
        free(px);
        app->running = false;
    }
}

/* How long the app may sleep before its next frame, in seconds: 0 when it animates (then *pace_until, when
 * not 0, is the time before which that frame should not start, for the pacing of software drawing), a
 * delay for a timer, < 0 for input only. */
static double cui__app_plan(cui_app *app, double *pace_until) {
    cui_ctx *ui = app->ui;
    double timeout;
    *pace_until = 0;
    if (app->desc.continuous || cui_needs_redraw(ui) || !app->presented_once) {
        /* Animation frames come at the display's rate. With vsync the swap waits for it; the
         * software renderer, and drivers that ignore the swap interval (software GL, settings
         * that force vsync off), are paced by the clock instead of drawing frames nobody sees.
         * The first picture waits for nothing (asking for the refresh rate can take 15 ms). */
        timeout = 0;
        double now = cui__plat_now();
        if (app->presented_once && (app->hz <= 0 || now - app->hz_checked > 2.0)) {   /* some clocks start at 0 */
            double hz = cui__plat_refresh_hz(app);
            app->hz = hz >= 24 && hz <= 1000 ? hz : 60;
            app->hz_checked = now;
        }
        if ((app->gl || app->gpu) && !app->desc.no_vsync && !app->vsync_off && !app->present_fast) {
            /* two runs of 20 frames in a row faster than the display: the swap does not wait
             * (one is not enough: after a pause a driver may queue a few frames without waiting) */
            if (app->pace_frames++ == 0) app->pace_start = app->last_present;
            else if (app->pace_frames == 21) {
                double span = app->last_present - app->pace_start;
                app->pace_fast = span > 0 && 20.0 / span > app->hz * 1.3 ? app->pace_fast + 1 : 0;
                if (app->pace_fast >= 2) app->vsync_off = true;
                app->pace_frames = 0;
            }
        }
        if (app->presented_once && ((!app->gl && !app->gpu) || app->desc.no_vsync || app->vsync_off || app->present_fast)) {
            /* one frame per period, counted from when the last one began; events that come
             * in the meantime are taken in but do not start the frame early */
            *pace_until = app->last_time + 1.0 / (app->desc.no_vsync && app->hz < 120 ? 120 : app->hz);
        }
    } else {
        app->pace_frames = 0;
        app->pace_fast = 0;
        float wake = cui_next_wakeup(ui);
        timeout = wake >= 0 ? wake : -1;
    }
    if ((app->gl_starting || app->gpu_start) && (timeout < 0 || timeout > 0.1)) timeout = 0.1;   /* the thread wakes the loop too; this is in case it cannot */
    return timeout;
}

/* cui_app_unpace_answers: a worker woke the window soon after typing, so what it brought is the answer to a key and
 * is drawn at once rather than at the next display period. */
static bool cui__app_answer_due(cui_app *app) {
    return app->unpace_s > 0 && app->woken && app->typed_at > 0 && cui__plat_now() - app->typed_at <= app->unpace_s;
}

void cui_app_unpace_answers(cui_app *app, double ms) {
    app = cui__app_or_current(app);
    if (!app) return;
    app->unpace_s = ms > 0 ? ms / 1000.0 : 0;
    app->typed_seen = app->ui->typed_seq;
    app->typed_at = 0;
}

bool cui_app_frame(cui_app *app) {
    if (app->in_live_resize) return app->running;
    cui__app_finish(app);
    if (!app->running) return false;
    double until, timeout = cui__app_plan(app, &until);
    if (until > 0)
        for (double left = until - cui__plat_now(); left > 0.0005 && app->running && !cui__app_answer_due(app); left = until - cui__plat_now())
            cui__plat_wait(app, left);
    CUI__PROBE(CUI_PROBE_SLEEP);
    cui__plat_wait(app, timeout);
    CUI__PROBE(CUI_PROBE_WAKE);
    if (!app->running) return false;
    if (app->gpu_start) cui__app_take_gpu(app, false);
    if (app->gl_starting) cui__app_take_gl(app, false);
    cui__app_begin(app);
    return true;
}

bool cui_app_frame_poll(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return false;
    cui__app_finish(app);
    if (!app->running) return false;
    cui__current_app = app;
    cui__plat_wait(app, 0);   /* this thread's messages, every window's, without sleeping */
    if (!app->running) return false;
    if (app->gpu_start) cui__app_take_gpu(app, false);
    if (app->gl_starting) cui__app_take_gl(app, false);
    cui__app_begin(app);
    return true;
}

void cui_app_present(cui_app *app) {
    app = cui__app_or_current(app);
    if (app) cui__app_finish(app);
}

/* When the app's next timer is due, in plat_now time, or < 0. Wake ups the frame asked for count from the end
 * of the frame; one asked for between frames (cui_request_wakeup) from when it is first seen here. The time stays
 * put while the loop wakes for other windows, as the frame's own wait would have kept it. */
static double cui__app_deadline(cui_app *app) {
    float w = cui_next_wakeup(app->ui);
    if (w != app->wake_seen) {
        app->wake_seen = w;
        app->wake_at = w >= 0 ? cui__plat_now() + w : -1;
    }
    return app->wake_at;
}

bool cui_app_pending(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return false;
    if (!app->running || app->woken || app->desc.continuous || !app->presented_once || cui_needs_redraw(app->ui)) return true;
    double now = cui__plat_now(), due = cui__app_deadline(app);
    if (due >= 0 && now >= due) return true;
    return (app->gl_starting || app->gpu_start) && now - app->idle_since >= 0.1;   /* as the plan: the OpenGL thread may not be able to wake us */
}

void cui_app_wait(cui_app *const *apps, int n) {
    cui_app *first = NULL;
    double limit = -1, pace = 0, now;
    for (int i = 0; i < n; i++) if (apps[i]) { cui__app_finish(apps[i]); if (!first) first = apps[i]; }
    if (!first) return;
    now = cui__plat_now();
    for (int i = 0; i < n; i++) {
        cui_app *a = apps[i];
        if (!a) continue;
        double until = 0, t = 0;
        if (a->running && !a->woken) {
            t = cui__app_plan(a, &until);
            if (t != 0 || until == 0) {   /* not animating: the timer's deadline, not its delay (see cui__app_deadline) */
                bool animating = a->desc.continuous || cui_needs_redraw(a->ui) || !a->presented_once;
                if (!animating) {
                    double due = cui__app_deadline(a);
                    t = due >= 0 ? (due > now ? due - now : 0) : -1;
                    if ((a->gl_starting || a->gpu_start) && (t < 0 || t > 0.1)) t = 0.1;
                }
            }
        }
        if (t == 0 && until > now) { if (!pace || until < pace) pace = until; continue; }   /* animating: due at the next period */
        if (t >= 0 && (limit < 0 || t < limit)) limit = t;
    }
    if (pace > 0 && (limit < 0 || pace - now < limit)) {
        /* the nearest frame period: events on the way are taken in, the frame still waits for it */
        for (double left = pace - now; left > 0.0005; left = pace - cui__plat_now()) {
            bool due = false;                     /* cui_app_unpace_answers: an answer to typing ends the wait */
            for (int i = 0; i < n && !due; i++) due = apps[i] && cui__app_answer_due(apps[i]);
            if (due) break;
            cui__plat_wait(first, left);
        }
        limit = 0;
    }
    CUI__PROBE(CUI_PROBE_SLEEP);
    cui__plat_wait(first, limit);
    CUI__PROBE(CUI_PROBE_WAKE);
    for (int i = 0; i < n; i++)
        if (apps[i] && !apps[i]->wake_tracked) apps[i]->woken = true;   /* the backend cannot tell which window it was */
}

/** Sets the function that draws while a backend's resize loop holds cui_app_frame. */
void cui_app_set_live_frame(cui_app *app, void (*frame)(cui_ctx *ui, void *user), void *user) {
    if (!app) return;
    app->frame_cb = frame;
    app->frame_user = frame ? user : NULL;
}

void cui__app_live_frame(cui_app *app) {
    /* called by backends while the OS runs a modal resize loop */
    if (app->gpu_exchange) return;
    if (!app->frame_cb || app->in_live_resize) {
        if (!app->in_frame) {
            const cui_draw_data *dd = cui_get_draw_data(app->ui);
            if (dd->vertex_count) cui__app_render(app);
        }
        return;
    }
    app->in_live_resize = true;
    if (app->in_frame) { cui_end_frame(app->ui); app->in_frame = false; }
    cui__app_begin(app);
    app->frame_cb(app->ui, app->frame_user);
    cui__app_render(app);
    app->in_live_resize = false;
}

/** Use the same callback for ordinary and live frames, then destroy the app on exit. */
static int cui__app_run(cui_app *app, void (*frame)(cui_ctx *ui, void *user), void *user) {
    if (!app) return 1;
    cui_app_set_live_frame(app, frame, user);
    while (cui_app_frame(app)) {
        if (frame) frame(app->ui, user);
    }
    cui_app_destroy(app);
    return 0;
}

int cui_app_run(const cui_app_desc *desc, void (*frame)(cui_ctx *ui, void *user), void *user) {
    return cui__app_run(cui_app_create(desc), frame, user);
}

int cui_app_run_with_backdrop(const cui_app_desc *desc, cui_window_backdrop backdrop, uint8_t opacity,
                              void (*frame)(cui_ctx *ui, void *user), void *user) {
    return cui__app_run(cui_app_create_with_backdrop(desc, backdrop, opacity), frame, user);
}

/** Renders a complete screenshot of the current UI. */
bool cui_app_screenshot(cui_app *app, void *rgba, int width, int height) {
    if (app->discard_frame || app->gpu_exchange) return false;
    const cui_draw_data *dd = cui_get_draw_data(app->ui);
    if (width < dd->width_px || height < dd->height_px || !rgba) return false;
#if CUI__APP_GPU
    if (app->gpu) {   /* the capture draws and presents the frame itself: once, not twice */
        if (app->in_frame) {
            cui_end_frame(app->ui);
            app->in_frame = false;
        }
        dd = cui_get_draw_data(app->ui);
#if defined(__linux__)
        cui__plat_x11_window(app);   /* the renderer reads the window's size from it */
#endif
        if (dd->width_px <= 0 || dd->height_px <= 0) return false;
#if defined(CUI_D3D12) && defined(_WIN32)
        app->gpu_exchange = cui__d3d12_warming(app->gpu);
#endif
        bool captured = cui_gpu_render_capture(app->gpu, dd, rgba);
        app->gpu_exchange = false;
#if defined(CUI_D3D12) && defined(_WIN32)
        if (!captured && app->desc.gpu_reset && cui__d3d12_lost(app->gpu)) cui_request_redraw(app->ui);
#endif
        if (!captured) return false;
        app->presented_once = true;
        app->last_present = cui__plat_now();
        return true;
    }
#endif
    if (app->in_frame) cui__app_render(app);
    cui_draw_data frame = cui__app_draw_data(app);
    dd = &frame;
    int w = dd->width_px, h = dd->height_px;
    if (app->gl) {
        /* re-render without swapping so the back buffer holds the frame */
        cui_gl_render(app->gl, dd, true);
        cui_gl_read_pixels(app->gl, w, h, rgba);
    } else {
        /* The caller may have cleared or reallocated the buffer at the same address. */
        cui__sw_render_screenshot(app->sw, dd, rgba, width * 4);
    }
    return true;
}

bool cui_app_file_dialog(cui_app *app, const cui_file_dialog_opts *opts, char *out, size_t cap) {
    cui_file_dialog_opts d;
    memset(&d, 0, sizeof d);
    if (!opts) opts = &d;
    if (!app) app = cui__current_app;
    if (!out || cap == 0 || !app) return false;
    out[0] = 0;
    bool ok = cui__plat_file_dialog(app, opts, out, cap);
    /* the dialog ran its own loop: input state is stale, and time jumped */
    cui_input_focus(app->ui, false);   /* releases keys, buttons and modifiers */
    cui_input_focus(app->ui, true);
    cui_input_mouse_leave(app->ui);
    app->last_time = cui__plat_now();
    cui_request_redraw(app->ui);
    return ok && out[0];
}

int cui_app_file_dialog_multi(cui_app *app, const cui_file_dialog_opts *opts, char *out, size_t cap) {
    cui_file_dialog_opts d;
    memset(&d, 0, sizeof d);
    if (opts) d = *opts;
    d.kind = CUI_FILE_OPEN;
    d.multi = true;
    if (!cui_app_file_dialog(app, &d, out, cap)) return 0;
    int n = 0;
    for (const char *p = out; *p; p += strlen(p) + 1) n++;
    return n;
}

bool cui_app_open_url(const char *url) { return url && *url && cui__plat_open_url(url); }

void cui_app_maximize(cui_app *app) {
    app = cui__app_or_current(app);
    /* a fixed-size window has no maximized state: on Win32 its borders are gone, and other
     * backends would still grow it */
    if (app && !app->desc.fixed_size && !cui__plat_is_fullscreen(app)) cui__plat_maximize(app);
}

void cui_app_minimize(cui_app *app) { app = cui__app_or_current(app); if (app) cui__plat_minimize(app); }

void cui_app_fullscreen(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return;
    if (cui__plat_window_state(app) == CUI_WINDOW_MINIMIZED) cui__plat_restore(app);   /* as cui_app_maximize brings it back */
    if (!cui__plat_is_fullscreen(app)) cui__plat_set_fullscreen(app, true);
}

void cui_app_restore(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return;
    if (cui_app_window_state(app) == CUI_WINDOW_FULLSCREEN) cui__plat_set_fullscreen(app, false);
    else cui__plat_restore(app);   /* a minimized fullscreen window comes back fullscreen */
}

void cui_app_set_position(cui_app *app, int x, int y) {
    app = cui__app_or_current(app);
    if (app && !cui__plat_is_fullscreen(app)) cui__plat_set_position(app, x, y);
}

bool cui__app_window_frame(void *user, cui_window_frame *frame) {
    cui_app *app = user;
    if (!app->title_bar) return false;
    cui_window_state state = cui_app_window_state(app);
    frame->maximized = state == CUI_WINDOW_MAXIMIZED || state == CUI_WINDOW_FULLSCREEN;   /* the button restores from both */
    frame->resizable = !app->desc.fixed_size;
    return true;
}

/** Route title bar buttons through the same window operations as native controls. */
void cui__app_window_button(void *user, cui_window_button button) {
    cui_app *app = user;
    switch (button) {
    case CUI_WINDOW_BUTTON_MINIMIZE: cui_app_minimize(app); break;
    case CUI_WINDOW_BUTTON_MAXIMIZE: cui_app_maximize(app); break;
    case CUI_WINDOW_BUTTON_RESTORE: cui_app_restore(app); break;
    case CUI_WINDOW_BUTTON_CLOSE: cui__app_request_close(app); break;   /* as the system's close button */
    }
}

cui_window_state cui_app_window_state(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return CUI_WINDOW_NORMAL;
    cui_window_state state = cui__plat_window_state(app);
    return state != CUI_WINDOW_MINIMIZED && cui__plat_is_fullscreen(app) ? CUI_WINDOW_FULLSCREEN : state;
}

bool cui_app_placement(cui_app *app, cui_window_placement *out) {
    app = cui__app_or_current(app);
    if (!app || !out) return false;
    memset(out, 0, sizeof *out);
    cui__plat_placement(app, out);
    return true;
}

/* the custom title bar's controls, on top of the calls above */
bool cui_app_is_maximized(cui_app *app) { return cui_app_window_state(app) == CUI_WINDOW_MAXIMIZED; }
void cui_app_toggle_maximize(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return;
    if (cui__plat_window_state(app) == CUI_WINDOW_MAXIMIZED) cui__plat_restore(app);
    else cui_app_maximize(app);
}

/* ---- the caret and idle frames (cui_app.h) ---- */

float cui_system_caret_blink(void) { return cui__plat_caret_blink(); }

bool cui_app_frames_on_change(cui_app *app, bool on) { app = cui__app_or_current(app); return app && cui__plat_frames_on_change(app, on); }
void cui_app_arm(cui_app *app) { app = cui__app_or_current(app); if (app) cui__plat_arm(app); }
bool cui_app_frame_due(cui_app *app) { app = cui__app_or_current(app); return !app || cui__plat_frame_due(app); }
void cui_app_request_frame(cui_app *app) { app = cui__app_or_current(app); if (app) cui__plat_request_frame(app); }
long cui_app_frames_skipped(cui_app *app) { app = cui__app_or_current(app); return app ? cui__plat_frames_skipped(app) : 0; }
bool cui_app_schedule(cui_app *app, int64_t ms, void (*tick)(void *user), void *user) {
    app = cui__app_or_current(app);
    return app && cui__plat_schedule(app, ms, tick, user);
}

/* ---- fullscreen (cui_app.h) ---- */

bool cui_app_set_fullscreen(cui_app *app, bool on) {
    app = cui__app_or_current(app);
    if (!app) return false;
    bool was = cui__plat_is_fullscreen(app);
    bool ok = cui__plat_request_fullscreen(app, on);
    if (ok && on && !was) app->fs_hint = true;
    return ok;
}
bool cui_app_is_fullscreen(cui_app *app) { app = cui__app_or_current(app); return app && cui__plat_is_fullscreen(app); }
float cui_app_fullscreen_strip(cui_app *app) { app = cui__app_or_current(app); return app ? cui__plat_fullscreen_strip(app) : 0; }
bool cui_app_fullscreen_peek(cui_app *app, float chrome_h, bool hold) {
    app = cui__app_or_current(app);
    return app && cui__plat_fullscreen_peek(app, chrome_h, hold);
}
void cui_app_fullscreen_end_peek(cui_app *app) { app = cui__app_or_current(app); if (app) cui__plat_fullscreen_end_peek(app); }
bool cui_app_fullscreen_hint(cui_app *app, const char *text) {
    app = cui__app_or_current(app);
    if (!app || !app->fs_hint || !cui__plat_is_fullscreen(app)) return false;
    app->fs_hint = false;
    cui_toast(app->ui, text && *text ? text : "Press F11 to exit full screen", .duration = 2.5f);
    return true;
}
void cui_app_fullscreen_sim_pointer(cui_app *app, bool on, int sx, int sy, int cx, int cy) {
    app = cui__app_or_current(app);
    if (app) cui__plat_fullscreen_sim_pointer(app, on, sx, sy, cx, cy);
}

#ifndef _WIN32
/* Only the Windows backend has these: elsewhere the caret blinks as it always did, every wake draws a frame, and the window
 * is not made fullscreen (cui_app.h). */
float cui__plat_caret_blink(void) { return 5.0f; }
bool cui__plat_frames_on_change(cui_app *app, bool on) { (void)app; (void)on; return false; }
void cui__plat_arm(cui_app *app) { (void)app; }
bool cui__plat_frame_due(cui_app *app) { (void)app; return true; }
void cui__plat_request_frame(cui_app *app) { (void)app; }
long cui__plat_frames_skipped(cui_app *app) { (void)app; return 0; }
bool cui__plat_schedule(cui_app *app, int64_t ms, void (*tick)(void *), void *user) { (void)app; (void)ms; (void)tick; (void)user; return false; }
bool cui__plat_request_fullscreen(cui_app *app, bool on) { (void)app; (void)on; return false; }
float cui__plat_fullscreen_strip(cui_app *app) { (void)app; return 0; }
bool cui__plat_fullscreen_peek(cui_app *app, float chrome_h, bool hold) { (void)app; (void)chrome_h; (void)hold; return false; }
void cui__plat_fullscreen_end_peek(cui_app *app) { (void)app; }
void cui__plat_fullscreen_sim_pointer(cui_app *app, bool on, int sx, int sy, int cx, int cy) { (void)app; (void)on; (void)sx; (void)sy; (void)cx; (void)cy; }
#endif
