/* Win32 backend (Windows 7 and later). Per-monitor DPI awareness, WGL
 * OpenGL 3.3 with a GDI software fallback, UTF-16 text input with the IME
 * placed at the caret, clipboard, dark title bars, a title bar drawn by the
 * app (cui_title_bar) and smooth live resizing. */
#include "cui_platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <ole2.h>
#include <dwmapi.h>
#include <imm.h>
#include <dwmapi.h>
#include "cui_win32_composition.h"

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif

#define CUI_GLAPI_WIN32 __stdcall
typedef HGLRC (WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);
typedef BOOL (WINAPI *PFN_wglSwapIntervalEXT)(int);
typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef HRESULT (WINAPI *PFN_SetProcessDpiAwareness)(int);
typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
typedef BOOL (WINAPI *PFN_AdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
typedef int (WINAPI *PFN_GetSystemMetricsForDpi)(int, UINT);
typedef struct cui__win32_accent { int state, flags, color, animation; } cui__win32_accent;
typedef struct cui__win32_composition { int attribute; void *data; SIZE_T size; } cui__win32_composition;
typedef BOOL (WINAPI *PFN_SetWindowCompositionAttribute)(HWND, cui__win32_composition *);
typedef HANDLE (WINAPI *PFN_CreateWaitableTimerExW)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);

#ifndef PFD_SUPPORT_COMPOSITION
#define PFD_SUPPORT_COMPOSITION 0x00008000
#endif

#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define CUI__DWMWA_SYSTEMBACKDROP_TYPE 38
#else
#define CUI__DWMWA_SYSTEMBACKDROP_TYPE DWMWA_SYSTEMBACKDROP_TYPE
#endif
#ifndef DWMWA_MICA_EFFECT
#define CUI__DWMWA_MICA_EFFECT 1029
#else
#define CUI__DWMWA_MICA_EFFECT DWMWA_MICA_EFFECT
#endif
/* Values of DWM_SYSTEMBACKDROP_TYPE on Windows 11 22H2 and later. */
#define CUI__DWMSBT_NONE 1
#define CUI__DWMSBT_MAINWINDOW 2
#define CUI__DWMSBT_TRANSIENTWINDOW 3
#define CUI__DWMSBT_TABBEDWINDOW 4

#define WGL_CONTEXT_MAJOR_VERSION_ARB_ 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB_ 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB_ 0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB_ 0x0001

enum { CUI__WIN32_CORNER_DIP = 8, CUI__WIN32_MAX_CORNER = 64 };

typedef struct {
    HWND hwnd;
    cui__win32_comp *composition;
    bool composition_retry;   /* one automatic retry per run of failed presents */
    HDC hdc;
    HMONITOR pace_monitor;
    HGLRC glrc;
    int width, height;     /* client pixels */
    float scale;
    bool tracking;
    bool nc_press;             /* a press on the maximize button, until its release is seen (or found missing by the timer) */
    ULONGLONG nc_done;         /* when the last such press ended (GetTickCount64) */
    WCHAR high_surrogate;
    RECT ime_caret;        /* the focused text field's caret in client pixels, where the IME opens */
    bool ime_caret_set;
    int sys_caret_h;       /* height of our hidden system caret, 0 while there is none */
    HCURSOR cursors[CUI_CURSOR_COUNT];
    cui_cursor cursor;
    bool in_size_move;
    double transition_until;   /* a DWM maximize, minimize or restore animation runs until then */
    bool swap_fast, vsync;     /* the swap interval is 0 for that animation; vsync as the app asked */
    bool legacy_mica;      /* the window has the Windows 11 21H2 Mica attribute set */
    PFN_wglSwapIntervalEXT set_swap_interval;
    BITMAPINFO bmi;
    HBITMAP alpha_bitmap;      /* 32-bpp DIB section used to present with alpha over a system backdrop */
    HDC alpha_dc;
    HGDIOBJ alpha_old;
    void *alpha_bits;
    int alpha_width, alpha_height;   /* the DIB's size in pixels; it is remade when the window changes size */
    uint8_t *scratch;          /* a GL frame read back for a layered window */
    size_t scratch_size;
    bool gl_composed;          /* the GL pixel format keeps alpha and composes with DWM */
    struct {
        int width, height, radius;
        bool updating;
        int inset[CUI__WIN32_MAX_CORNER];   /* how far each corner row is clipped at both ends */
    } shape;
    struct {
        bool on, leaving;          /* leaving: the placement below is already in its monitor's pixels */
        LONG_PTR style;            /* the style, placement and saved placement of the window underneath */
        WINDOWPLACEMENT placement;
        cui_window_placement saved;
    } full;
    HANDLE timer;          /* timed waits: high resolution where Windows has it (10 1803 and later) */
    bool instant_show;     /* first software frame during D3D12 startup */
    bool show_pending;     /* shown with the first picture (cui__plat_show) */
    bool ole_drop;         /* the window is an OLE drop target (cui_app_desc.file_hover) */
    /* cui_app_frames_on_change */
    bool idle_on;          /* the subclass is in */
    bool idle_own;         /* a message reached the window since cui_app_arm (or cui_app_request_frame) */
    bool idle_waiting;     /* between cui_app_arm and cui_app_frame_due */
    long idle_skipped;
    /* cui_app_set_fullscreen */
    bool fs_want, fs_posted;
    bool fs_peek, fs_hold;
    bool fs_sim;           /* tests: the pointer is at fs_sim_pt (screen coordinates) */
    POINT fs_sim_pt;
    bool fs_was_max;
    RECT fs_max_rect;      /* the maximized window's rectangle before entering: leaving puts it back in one step */
    int frame_dark;        /* the theme the system's frame was last set to: 1 dark, 0 light, -1 not yet */
    /* cui_app_desc.rounded_frame */
    COLORREF outline;      /* the outline color DWM was last given */
    bool outline_set, outline_failed;   /* failed: DWM has no such attribute (before Windows 11) */
} cui__win32;

#define CUI__FS_MSG (WM_APP + 0x52)   /* posted: make the window match fs_want, between frames */
#define CUI__WAKE_MSG (WM_APP + 0x53) /* a worker woke this window, also in cui_app_wait */
#define CUI__FS_STRIP_PX 2            /* the top rows of a fullscreen window that stay the app's: the pointer there asks for the chrome */

static void cui__win32_fs_post(cui_app *app, cui__win32 *w);
static void cui__win32_fs_apply(cui_app *app, cui__win32 *w);

static HMODULE cui__opengl32;
static PFN_GetDpiForWindow cui__GetDpiForWindow;
static PFN_AdjustWindowRectExForDpi cui__AdjustWindowRectExForDpi;
static PFN_GetSystemMetricsForDpi cui__GetSystemMetricsForDpi;

static cui__win32 *cui__w(cui_app *app) { return app->plat; }
static void cui__win32_alpha_dib_release(cui__win32 *w);
static uint8_t *cui__win32_scratch(cui__win32 *w, size_t size);
static bool cui__win32_alpha_dib(cui_app *app, int width, int height);
static bool cui__win32_present_layered(cui_app *app, const void *bgra, int width, int height, int stride);
static bool cui__win32_set_backdrop_frame(cui_app *app, bool layered, bool material);
static void *cui__win32_sw_surface(cui_app *app, int width, int height, int *stride);
static bool cui__win32_sw_surface_holds(cui_app *app, int width, int height);

/* OpenGL frame pacing. With the swap interval at 1 some drivers (Intel here) block in the
 * first buffer upload of the next frame until the flip, spinning a core: scrolling a big
 * file cost 13 ms and a whole core per frame. So by default the swap interval is 0 and the
 * frame waits for the compositor with DwmFlush() after SwapBuffers: still one frame per
 * refresh and no tearing (DWM counters: composed == refreshes == swaps, nothing dropped),
 * about 1-2 ms per frame and a sixth of the CPU. Only when vsync is wanted.
 * CUI_GL_PACE=flush (default) | timer (sleep to the next vblank from DwmGetCompositionTimingInfo)
 *             | swap (the old way: swap interval 1). CUI_GL_PACE_STATS=1 prints DWM counters at exit. */
typedef HRESULT (WINAPI *PFN_DwmFlush)(void);
typedef HRESULT (WINAPI *PFN_DwmGetCompositionTimingInfo)(HWND, DWM_TIMING_INFO *);
static int cui__w32pace_mode = -1;   /* -1 unread, 0 off, 1 flush, 2 timer */
static PFN_DwmFlush cui__w32pace_flush;
static PFN_DwmGetCompositionTimingInfo cui__w32pace_timing;
static DWM_TIMING_INFO cui__w32pace_t0;
static unsigned long cui__w32pace_swaps;
static bool cui__w32pace_stats;
static bool cui__w32pace_vsync = true;   /* pace only when the app wants vsync */

static int cui__w32pace_get(void) {
    if (cui__w32pace_mode >= 0) return cui__w32pace_mode;
    const char *v = getenv("CUI_GL_PACE");
    cui__w32pace_mode = !v || !strcmp(v, "flush") ? 1 : !strcmp(v, "timer") ? 2 : 0;
    cui__w32pace_stats = getenv("CUI_GL_PACE_STATS") != NULL;
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        cui__w32pace_flush = (PFN_DwmFlush)(void *)GetProcAddress(dwm, "DwmFlush");
        cui__w32pace_timing = (PFN_DwmGetCompositionTimingInfo)(void *)GetProcAddress(dwm, "DwmGetCompositionTimingInfo");
    }
    if (!cui__w32pace_flush || !cui__w32pace_timing) cui__w32pace_mode = 0;
    return cui__w32pace_mode;
}

static void cui__w32pace_wait(cui__win32 *w) {
    if (cui__w32pace_mode == 1) { cui__w32pace_flush(); return; }
    DWM_TIMING_INFO t;
    memset(&t, 0, sizeof t);
    t.cbSize = sizeof t;
    if (FAILED(cui__w32pace_timing(NULL, &t)) || !t.qpcRefreshPeriod) { cui__w32pace_flush(); return; }
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    unsigned long long period = t.qpcRefreshPeriod, last = t.qpcVBlank;
    unsigned long long next = last;
    if ((unsigned long long)now.QuadPart >= last) next = last + ((unsigned long long)now.QuadPart - last) / period * period + period;
    long long ticks = (long long)(next - (unsigned long long)now.QuadPart);
    if (ticks <= 0 || !w->timer) return;
    LARGE_INTEGER due;
    due.QuadPart = -(ticks * 10000000LL / freq.QuadPart);   /* 100 ns units, relative */
    if (SetWaitableTimer(w->timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(w->timer, 100);
}

static void cui__w32pace_report(void) {
    DWM_TIMING_INFO t;
    if (!cui__w32pace_stats || !cui__w32pace_timing) return;
    memset(&t, 0, sizeof t);
    t.cbSize = sizeof t;
    if (FAILED(cui__w32pace_timing(NULL, &t))) return;
    fprintf(stderr, "pace=%d swaps=%lu dwm_composed=%llu dwm_refreshes=%llu dwm_dropped=%llu dwm_missed=%llu\n", cui__w32pace_mode, cui__w32pace_swaps,
            (unsigned long long)(t.cFrame - cui__w32pace_t0.cFrame), (unsigned long long)(t.cRefresh - cui__w32pace_t0.cRefresh),
            (unsigned long long)(t.cFramesDropped - cui__w32pace_t0.cFramesDropped), (unsigned long long)(t.cFramesMissed - cui__w32pace_t0.cFramesMissed));
}

double cui__plat_now(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

const char *cui__plat_name(void) { return "win32"; }

int cui__plat_system_dark(void) {
    HKEY key;
    DWORD value = 1, size = sizeof value;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return -1;
    LONG r = RegQueryValueExW(key, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&value, &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS) return -1;
    return value == 0 ? 1 : 0;
}

/* The message source API is optional on older Windows versions. A native
 * touchpad can send integral deltas during the same gesture as fractional ones. */
typedef struct { int device, origin; } cui__win32_source;
typedef BOOL (WINAPI *cui__win32_source_fn)(cui__win32_source *);
static cui__win32_source_fn cui__win32_message_source;

static void cui__win32_wheel(cui_ctx *ui, float dx, float dy) {
    cui__win32_source source;
    if (ui->smooth_motion && cui__win32_message_source && cui__win32_message_source(&source) &&
        source.device == 0x10 /* IMDT_TOUCHPAD */) ui->precise_wheel = true;
    cui_input_scroll(ui, dx, dy);
}

static void cui__win32_motion(cui_ctx *ui) {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        ui->system_reduced = !enabled;
        cui__sync_motion(ui);
    }
}

static void cui__win32_dpi_awareness(void) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    PFN_SetProcessDpiAwarenessContext ctx = user32 ? (PFN_SetProcessDpiAwarenessContext)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
    if (user32) {
        cui__win32_message_source = (cui__win32_source_fn)(void *)GetProcAddress(user32, "GetCurrentInputMessageSource");
        cui__GetDpiForWindow = (PFN_GetDpiForWindow)(void *)GetProcAddress(user32, "GetDpiForWindow");
        cui__AdjustWindowRectExForDpi = (PFN_AdjustWindowRectExForDpi)(void *)GetProcAddress(user32, "AdjustWindowRectExForDpi");
        cui__GetSystemMetricsForDpi = (PFN_GetSystemMetricsForDpi)(void *)GetProcAddress(user32, "GetSystemMetricsForDpi");
    }
    if (ctx && ctx((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */)) return;
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        PFN_SetProcessDpiAwareness f = (PFN_SetProcessDpiAwareness)(void *)GetProcAddress(shcore, "SetProcessDpiAwareness");
        bool ok = f && SUCCEEDED(f(2));
        FreeLibrary(shcore);
        if (ok) return;
    }
    SetProcessDPIAware();
}

static float cui__win32_window_scale(HWND hwnd) {
    const char *env = getenv("CUI_SCALE");
    if (env) { float s = (float)atof(env); if (s > 0.25f && s < 8) return s; }
    UINT dpi = 96;
    if (cui__GetDpiForWindow && hwnd) dpi = cui__GetDpiForWindow(hwnd);
    else {
        HDC dc = GetDC(NULL);
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(NULL, dc);
    }
    return dpi > 0 ? (float)dpi / 96.0f : 1.0f;
}

static void cui__win32_dark_titlebar(HWND hwnd, bool dark) {
    BOOL v = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &v, sizeof v))) DwmSetWindowAttribute(hwnd, 19, &v, sizeof v);
}

/* An Acrylic accent, unlike the system backdrop types, can keep blurring when
 * unfocused. It uses the same layered presentation as translucency. */
static bool cui__win32_legacy_acrylic(HWND hwnd, bool enable, bool dark) {
    static PFN_SetWindowCompositionAttribute set;
    static bool tried;
    if (!tried) {
        tried = true;
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32)
            set = (PFN_SetWindowCompositionAttribute)(void *)GetProcAddress(user32, "SetWindowCompositionAttribute");
    }
    if (!set) return false;
    cui__win32_accent accent;
    memset(&accent, 0, sizeof accent);
    if (enable) {
        accent.state = 4;          /* ACCENT_ENABLE_ACRYLICBLURBEHIND */
        accent.color = dark ? 0x66000000 : 0x66FFFFFF;   /* ABGR: the theme's tint */
    }
    cui__win32_composition data;
    data.attribute = 19;           /* WCA_ACCENT_POLICY */
    data.data = &accent;
    data.size = sizeof accent;
    return set(hwnd, &data) != FALSE;
}

static bool cui__win32_set_material(cui__win32 *w, int type) {
    if (w->legacy_mica && type != CUI__DWMSBT_MAINWINDOW) {
        /* Reset the attribute itself: removing the glass margins does not disable Mica. */
        BOOL mica = FALSE;
        if (SUCCEEDED(DwmSetWindowAttribute(w->hwnd, CUI__DWMWA_MICA_EFFECT, &mica, sizeof mica)))
            w->legacy_mica = false;
    }
    if (SUCCEEDED(DwmSetWindowAttribute(w->hwnd, CUI__DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof type))) return true;
    if (type != CUI__DWMSBT_MAINWINDOW) return type == CUI__DWMSBT_NONE;
    BOOL mica = TRUE;   /* Windows 11 21H2, before SYSTEMBACKDROP_TYPE */
    w->legacy_mica = SUCCEEDED(DwmSetWindowAttribute(w->hwnd, CUI__DWMWA_MICA_EFFECT, &mica, sizeof mica));
    return w->legacy_mica;
}

static bool cui__win32_layered(HWND hwnd) { return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) != 0; }

static bool cui__win32_is_layered_backdrop(cui_window_backdrop backdrop) {
    return backdrop == CUI_BACKDROP_TRANSLUCENT || backdrop == CUI_BACKDROP_BLUR_ALWAYS;
}

static bool cui__win32_software_glass(const cui_app *app) {
    const cui__win32 *w = app->plat;
    return app->sw && w && !w->composition && app->backdrop.active != CUI_BACKDROP_NONE &&
           !cui__win32_is_layered_backdrop(app->backdrop.active);
}

static cui_window_backdrop cui__win32_set_backdrop(cui_app *app, cui_window_backdrop backdrop) {
    cui__win32 *w = cui__w(app);
    if (w->composition) {
        int type = CUI__DWMSBT_NONE;
        if (backdrop == CUI_BACKDROP_WINDOW) type = CUI__DWMSBT_MAINWINDOW;
        else if (backdrop == CUI_BACKDROP_SIDEBAR) type = CUI__DWMSBT_TABBEDWINDOW;
        else if (backdrop == CUI_BACKDROP_POPOVER || backdrop == CUI_BACKDROP_BLUR) type = CUI__DWMSBT_TRANSIENTWINDOW;
        bool always = backdrop == CUI_BACKDROP_BLUR_ALWAYS;
        if (!always) (void)cui__win32_comp_blur(w->composition, false);
        if (SUCCEEDED(DwmSetWindowAttribute(w->hwnd, CUI__DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof type))) {
            if (!always) return backdrop;
            if (cui__win32_comp_blur(w->composition, true)) {
                if (cui__win32_comp_blur_attached(w->composition)) return backdrop;
                app->backdrop.pending = backdrop;
                return CUI_BACKDROP_NONE;
            }
        }
        if (always) (void)cui__win32_comp_blur(w->composition, false);
        type = CUI__DWMSBT_NONE;
        DwmSetWindowAttribute(w->hwnd, CUI__DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof type);
        return CUI_BACKDROP_NONE;
    }
    /* An opaque swapchain or GL format cannot preserve the frame's alpha. */
    if (app->gpu || (app->gl && !w->gl_composed)) backdrop = CUI_BACKDROP_NONE;
    if (backdrop == app->backdrop.active) return backdrop;

    HWND hwnd = w->hwnd;
    bool always = backdrop == CUI_BACKDROP_BLUR_ALWAYS;
    bool dark = cui_get_theme_mode(app->ui) == CUI_THEME_DARK;
    MARGINS margins = {0};
    bool layered = cui__win32_is_layered_backdrop(backdrop);
    if (!cui__win32_set_backdrop_frame(app, layered, backdrop != CUI_BACKDROP_NONE && !layered))
        return app->backdrop.active;   /* the previous material is still installed */
    if (app->backdrop.active == CUI_BACKDROP_BLUR_ALWAYS && !always)
        (void)cui__win32_legacy_acrylic(hwnd, false, dark);
    cui__win32_dark_titlebar(hwnd, dark);
    w->frame_dark = dark;

    int type = CUI__DWMSBT_NONE;
    if (backdrop == CUI_BACKDROP_WINDOW) type = CUI__DWMSBT_MAINWINDOW;
    else if (backdrop == CUI_BACKDROP_SIDEBAR) type = CUI__DWMSBT_TABBEDWINDOW;
    else if (backdrop == CUI_BACKDROP_POPOVER || backdrop == CUI_BACKDROP_BLUR) type = CUI__DWMSBT_TRANSIENTWINDOW;
    if (backdrop != CUI_BACKDROP_NONE)
        margins.cxLeftWidth = margins.cxRightWidth = margins.cyTopHeight = margins.cyBottomHeight = -1;
    HRESULT extended = DwmExtendFrameIntoClientArea(hwnd, &margins);
    if ((type != CUI__DWMSBT_NONE && FAILED(extended)) || !cui__win32_set_material(w, type)) goto opaque;
    if (always && !cui__win32_legacy_acrylic(hwnd, true, dark)) goto opaque;
    return backdrop;

opaque:
    /* Clear any partially applied material. If the frame rollback leaves a
     * layered HWND, keep presenting with per-pixel alpha instead of GDI or a swap. */
    if (always) (void)cui__win32_legacy_acrylic(hwnd, false, dark);
    margins = (MARGINS){0};
    (void)cui__win32_set_material(w, CUI__DWMSBT_NONE);
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    if (!cui__win32_set_backdrop_frame(app, false, false) && cui__win32_layered(hwnd))
        return CUI_BACKDROP_TRANSLUCENT;
    return CUI_BACKDROP_NONE;
}

/* cui_app_desc.rounded_frame: the outline in the theme's strong border color laid on its background (DWM takes
 * an opaque color), set again whenever the theme changes it. Fails once, quietly, before Windows 11. */
static void cui__win32_sync_outline(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!app->desc.rounded_frame || !app->desc.custom_titlebar || !w || !w->hwnd || w->outline_failed) return;
    cui_color bg = app->ui->theme.colors[CUI_TOKEN_BACKGROUND], line = app->ui->theme.colors[CUI_TOKEN_BORDER_STRONG];
    int a = line.a;
    COLORREF c = RGB((bg.r * (255 - a) + line.r * a) / 255, (bg.g * (255 - a) + line.g * a) / 255,
                     (bg.b * (255 - a) + line.b * a) / 255);
    if (w->outline_set && c == w->outline) return;
    if (FAILED(DwmSetWindowAttribute(w->hwnd, 34 /* DWMWA_BORDER_COLOR */, &c, sizeof c))) { w->outline_failed = true; return; }
    w->outline = c;
    w->outline_set = true;
}

/* cui_app_desc.rounded_frame, once when the window is made: Windows 11's round corners, which a window whose content
 * covers its frame does not get by itself, and the outline. */
static void cui__win32_rounded_frame(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!app->desc.rounded_frame || !app->desc.custom_titlebar) return;
    DWORD round = 2;   /* DWMWCP_ROUND */
    if (FAILED(DwmSetWindowAttribute(w->hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof round))) {
        w->outline_failed = true;   /* not Windows 11: no outline either */
        return;
    }
    cui__win32_sync_outline(app);
}

/* The system's title bar and frame follow the app's theme: also when the app switches it with
 * cui_set_theme, which no window message reports, so the loop checks before each wait. */
static void cui__win32_sync_frame_theme(cui_app *app) {
    cui__win32 *w = cui__w(app);
    cui__win32_sync_outline(app);
    int dark = cui_get_theme_mode(app->ui) == CUI_THEME_DARK;
    if (!w || !w->hwnd || dark == w->frame_dark) return;
    w->frame_dark = dark;
    cui__win32_dark_titlebar(w->hwnd, dark != 0);
    if (!w->composition && app->backdrop.active == CUI_BACKDROP_BLUR_ALWAYS)
        (void)cui__win32_legacy_acrylic(w->hwnd, true, dark != 0);
}

static int cui__win32_mods(void) {
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= CUI_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= CUI_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= CUI_MOD_ALT;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= CUI_MOD_SUPER;
    return m;
}

static cui_key cui__win32_key(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return (cui_key)(CUI_KEY_A + (int)(vk - 'A'));
    if (vk >= '0' && vk <= '9') return (cui_key)(CUI_KEY_0 + (int)(vk - '0'));
    if (vk >= VK_F1 && vk <= VK_F12) return (cui_key)(CUI_KEY_F1 + (int)(vk - VK_F1));
    switch (vk) {
    case VK_TAB: return CUI_KEY_TAB;
    case VK_RETURN: return CUI_KEY_ENTER;
    case VK_ESCAPE: return CUI_KEY_ESCAPE;
    case VK_BACK: return CUI_KEY_BACKSPACE;
    case VK_DELETE: return CUI_KEY_DELETE;
    case VK_SPACE: return CUI_KEY_SPACE;
    case VK_LEFT: return CUI_KEY_LEFT;
    case VK_RIGHT: return CUI_KEY_RIGHT;
    case VK_UP: return CUI_KEY_UP;
    case VK_DOWN: return CUI_KEY_DOWN;
    case VK_HOME: return CUI_KEY_HOME;
    case VK_END: return CUI_KEY_END;
    case VK_PRIOR: return CUI_KEY_PAGE_UP;
    case VK_NEXT: return CUI_KEY_PAGE_DOWN;
    case VK_OEM_MINUS: return CUI_KEY_MINUS;
    case VK_OEM_PLUS: return CUI_KEY_EQUAL;
    case VK_OEM_COMMA: return CUI_KEY_COMMA;
    case VK_OEM_PERIOD: return CUI_KEY_PERIOD;
    case VK_OEM_2: return CUI_KEY_SLASH;
    case VK_OEM_5: return CUI_KEY_BACKSLASH;
    case VK_OEM_3: return CUI_KEY_GRAVE;
    case VK_INSERT: return CUI_KEY_INSERT;
    case VK_OEM_4: return CUI_KEY_LEFT_BRACKET;
    case VK_OEM_6: return CUI_KEY_RIGHT_BRACKET;
    case VK_OEM_1: return CUI_KEY_SEMICOLON;
    case VK_OEM_7: return CUI_KEY_APOSTROPHE;
    default: return CUI_KEY_NONE;
    }
}

static void cui__win32_set_cursor(void *user, cui_cursor c) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    if ((int)c < 0 || c >= CUI_CURSOR_COUNT) return;
    w->cursor = c;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(w->hwnd, &p);
    if (p.x >= 0 && p.y >= 0 && p.x < w->width && p.y < w->height) SetCursor(w->cursors[c]);
}

static void cui__win32_set_clip(void *user, const char *utf8) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0 || !OpenClipboard(w->hwnd)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)n * sizeof(WCHAR));
    if (mem) {
        WCHAR *dst = GlobalLock(mem);
        MultiByteToWideChar(CP_UTF8, 0, utf8, -1, dst, n);
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    }
    CloseClipboard();
}

static const char *cui__win32_get_clip(void *user) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    if (!OpenClipboard(w->hwnd)) return NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const char *result = NULL;
    if (h) {
        const WCHAR *src = GlobalLock(h);
        if (src) {
            int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, NULL, 0, NULL, NULL);
            if (n > 0) {
                char *buf = malloc((size_t)n);
                if (buf) {
                    WideCharToMultiByte(CP_UTF8, 0, src, -1, buf, n, NULL, NULL);
                    /* drop carriage returns */
                    char *o = buf;
                    for (char *p = buf; *p; p++) if (*p != '\r') *o++ = *p;
                    *o = 0;
                    cui__app_set_clipboard_cache(app, buf);
                    free(buf);
                    result = app->clipboard;
                }
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return result;
}

/* The app's answer for a screen point inside its window, as a WM_NCHITTEST result. */
static LRESULT cui__win32_hit(cui_app *app, HWND hwnd, POINT pt, float scale) {
    if (!app->desc.hit_test) return HTCLIENT;
    ScreenToClient(hwnd, &pt);
    switch (app->desc.hit_test(app->desc.hit_test_user, (float)pt.x / scale, (float)pt.y / scale)) {
    case CUI_WINDOW_HIT_CAPTION: return HTCAPTION;
    case CUI_WINDOW_HIT_MIN: return HTMINBUTTON;
    case CUI_WINDOW_HIT_MAX: return app->desc.fixed_size ? HTCLIENT : HTMAXBUTTON;
    case CUI_WINDOW_HIT_CLOSE: return HTCLOSE;
    default: return HTCLIENT;
    }
}

/* Tells the input method where the caret is: the composition window starts at
 * the caret and the candidate list opens under the line without covering it.
 * IMEs differ in what they read, so each form is set. Chinese IMEs running
 * through TSF take the candidate position, Japanese and Korean IMEs the
 * excluded rectangle, and older IMEs, magnifiers and screen readers follow the
 * system caret, which stays hidden: CUI draws its own. */
static void cui__win32_place_ime(cui__win32 *w) {
    if (!w->ime_caret_set) return;
    RECT c = w->ime_caret;
    if (GetFocus() == w->hwnd) {
        int h = (int)(c.bottom - c.top);
        if (w->sys_caret_h != h) {
            if (w->sys_caret_h) DestroyCaret();
            w->sys_caret_h = CreateCaret(w->hwnd, NULL, 1, h) ? h : 0;
        }
        if (w->sys_caret_h) SetCaretPos(c.left, c.top);
    }
    HIMC imc = ImmGetContext(w->hwnd);
    if (!imc) return;   /* no IME for this window or this keyboard layout */
    COMPOSITIONFORM comp;
    memset(&comp, 0, sizeof comp);
    comp.dwStyle = CFS_POINT;
    comp.ptCurrentPos.x = c.left;
    comp.ptCurrentPos.y = c.top;
    ImmSetCompositionWindow(imc, &comp);
    CANDIDATEFORM cand;
    memset(&cand, 0, sizeof cand);
    cand.dwIndex = 0;
    cand.dwStyle = CFS_CANDIDATEPOS;
    cand.ptCurrentPos.x = c.left;
    cand.ptCurrentPos.y = c.bottom;
    ImmSetCandidateWindow(imc, &cand);
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos.y = c.top;
    cand.rcArea = c;
    ImmSetCandidateWindow(imc, &cand);
    ImmReleaseContext(w->hwnd, imc);
}

/* CUI calls this every frame a text field has focus, with the caret in window
 * points; the IME is told only when the caret moved. */
static void cui__win32_text_input_rect(void *user, cui_rect caret) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    float s = w->scale;
    RECT r;
    r.left = (LONG)floorf(caret.x * s);
    r.top = (LONG)floorf(caret.y * s);
    r.right = r.left + CUI_MAX(1, (LONG)ceilf(caret.w * s));
    r.bottom = r.top + CUI_MAX(1, (LONG)ceilf(caret.h * s));
    if (w->ime_caret_set && EqualRect(&r, &w->ime_caret)) return;
    w->ime_caret = r;
    w->ime_caret_set = true;
    cui__win32_place_ime(w);
}

/* Files dropped from the OS: the paths of a drop (WM_DROPFILES or OLE) go to the frame as one drop at (x, y). */
static void cui__win32_deliver_drop(cui_app *app, HDROP drop, float x, float y) {
    UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
    if (n > 64) n = 64;
    char *paths[64] = { 0 };   /* zeroed: MinGW cannot tell that only the first `got` are read */
    int got = 0;
    for (UINT i = 0; i < n; i++) {
        UINT len = DragQueryFileW(drop, i, NULL, 0);
        WCHAR *wbuf = (WCHAR *)malloc(sizeof(WCHAR) * (len + 1));
        if (!wbuf) continue;
        DragQueryFileW(drop, i, wbuf, len + 1);
        int u = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, NULL, 0, NULL, NULL);
        char *ubuf = u > 0 ? (char *)malloc((size_t)u) : NULL;
        if (ubuf) { WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, ubuf, u, NULL, NULL); paths[got++] = ubuf; }
        free(wbuf);
    }
    cui_input_file_drop(app->ui, (const char *const *)paths, got, x, y);
    for (int i = 0; i < got; i++) free(paths[i]);
}

/* OLE drop target (cui_app_desc.file_hover): the same drop, and the hover before it */
typedef struct cui__win32_dt {
    IDropTarget iface;
    LONG refs;
    cui_app *app;
} cui__win32_dt;

static const GUID cui__iid_unknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID cui__iid_droptarget = { 0x00000122, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

static bool cui__win32_dt_has_files(IDataObject *obj) {
    FORMATETC fe = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    return obj && obj->lpVtbl->QueryGetData(obj, &fe) == S_OK;
}

static void cui__win32_dt_point(cui_app *app, POINTL pt, float *x, float *y) {
    cui__win32 *w = cui__w(app);
    POINT p = { pt.x, pt.y };
    ScreenToClient(w->hwnd, &p);
    *x = (float)p.x / w->scale;
    *y = (float)p.y / w->scale;
}

static HRESULT STDMETHODCALLTYPE cui__dt_qi(IDropTarget *t, REFIID riid, void **out) {
    if (IsEqualGUID(riid, &cui__iid_unknown) || IsEqualGUID(riid, &cui__iid_droptarget)) {
        *out = t;
        t->lpVtbl->AddRef(t);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE cui__dt_addref(IDropTarget *t) { return (ULONG)InterlockedIncrement(&((cui__win32_dt *)t)->refs); }
static ULONG STDMETHODCALLTYPE cui__dt_release(IDropTarget *t) {
    LONG n = InterlockedDecrement(&((cui__win32_dt *)t)->refs);
    if (n == 0) free(t);
    return (ULONG)n;
}
static HRESULT STDMETHODCALLTYPE cui__dt_enter(IDropTarget *t, IDataObject *obj, DWORD keys, POINTL pt, DWORD *effect) {
    (void)keys;
    cui_app *app = ((cui__win32_dt *)t)->app;
    if (!cui__win32_dt_has_files(obj)) { *effect = DROPEFFECT_NONE; return S_OK; }
    float x, y;
    cui__win32_dt_point(app, pt, &x, &y);
    cui_input_file_hover(app->ui, true, x, y);
    *effect = DROPEFFECT_COPY;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cui__dt_over(IDropTarget *t, DWORD keys, POINTL pt, DWORD *effect) {
    (void)keys;
    cui_app *app = ((cui__win32_dt *)t)->app;
    float x, y;
    cui__win32_dt_point(app, pt, &x, &y);
    cui_input_file_hover(app->ui, true, x, y);
    *effect = DROPEFFECT_COPY;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cui__dt_leave(IDropTarget *t) {
    cui_input_file_hover(((cui__win32_dt *)t)->app->ui, false, 0, 0);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cui__dt_drop(IDropTarget *t, IDataObject *obj, DWORD keys, POINTL pt, DWORD *effect) {
    (void)keys;
    cui_app *app = ((cui__win32_dt *)t)->app;
    *effect = DROPEFFECT_NONE;
    cui_input_file_hover(app->ui, false, 0, 0);
    FORMATETC fe = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm;
    memset(&sm, 0, sizeof sm);
    if (!obj || obj->lpVtbl->GetData(obj, &fe, &sm) != S_OK) return S_OK;
    float x, y;
    cui__win32_dt_point(app, pt, &x, &y);
    cui__win32_deliver_drop(app, (HDROP)sm.hGlobal, x, y);
    ReleaseStgMedium(&sm);
    *effect = DROPEFFECT_COPY;
    SetForegroundWindow(cui__w(app)->hwnd);
    return S_OK;
}
static IDropTargetVtbl cui__dt_vtbl = { cui__dt_qi, cui__dt_addref, cui__dt_release, cui__dt_enter, cui__dt_over, cui__dt_leave, cui__dt_drop };

/* true when the window takes drops through OLE; false leaves it to WM_DROPFILES */
static bool cui__win32_dt_register(cui_app *app, HWND hwnd) {
    HRESULT hr = OleInitialize(NULL);
    if (hr != S_OK && hr != S_FALSE) return false;
    cui__win32_dt *dt = (cui__win32_dt *)calloc(1, sizeof *dt);
    if (!dt) return false;
    dt->iface.lpVtbl = &cui__dt_vtbl;
    dt->refs = 1;
    dt->app = app;
    if (RegisterDragDrop(hwnd, &dt->iface) != S_OK) { free(dt); return false; }
    return true;   /* the registration holds the other reference; RevokeDragDrop releases it */
}

/* A system metric at a DPI; 0 is the system DPI, for Windows before 10 1607. */
static int cui__win32_metric(int metric, UINT dpi) {
    return cui__GetSystemMetricsForDpi && dpi ? cui__GetSystemMetricsForDpi(metric, dpi) : GetSystemMetrics(metric);
}

static UINT cui__win32_dpi(HWND hwnd) { return cui__GetDpiForWindow ? cui__GetDpiForWindow(hwnd) : 0; }

/* The frame around the content at a DPI (0: the system DPI); left and top are negative or zero.
 * With a title bar drawn by the app the window keeps the sizing border on its sides and its
 * bottom, and the top, where the system's title bar was, is content. */
static RECT cui__win32_frame_at(bool title_bar, DWORD style, UINT dpi) {
    RECT r = { 0, 0, 0, 0 };
    if (title_bar) {
        bool sizable = (style & WS_THICKFRAME) != 0;
        int pad = cui__win32_metric(SM_CXPADDEDBORDER, dpi);
        r.right = cui__win32_metric(sizable ? SM_CXSIZEFRAME : SM_CXFIXEDFRAME, dpi) + pad;
        r.left = -r.right;
        r.bottom = cui__win32_metric(sizable ? SM_CYSIZEFRAME : SM_CYFIXEDFRAME, dpi) + pad;
    } else if (cui__AdjustWindowRectExForDpi && dpi) {
        cui__AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    } else {
        AdjustWindowRectEx(&r, style, FALSE, 0);
    }
    return r;
}

static int cui__win32_visible_border(HWND hwnd) {
    UINT border = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, 37 /* DWMWA_VISIBLE_FRAME_BORDER_THICKNESS */, &border, sizeof border)))
        return (int)border;
    return 1;
}

/* The window's style, or while it is fullscreen the style it goes back to. */
static LONG_PTR cui__win32_window_style(cui__win32 *w) {
    return w->full.on ? w->full.style : GetWindowLongPtrW(w->hwnd, GWL_STYLE);
}

/* The frame around the window's content at its DPI, in the normal state; left and top are negative.
 * None with the app's own custom_titlebar (the content is the whole window). */
static RECT cui__win32_frame(cui_app *app, HWND hwnd) {
    if (app->desc.custom_titlebar || cui__win32_layered(hwnd)) return (RECT){0};
    RECT r = cui__win32_frame_at(app->title_bar, (DWORD)GetWindowLongW(hwnd, GWL_STYLE), cui__win32_dpi(hwnd));
    if (app->title_bar && cui__w(app)->composition) r.top = -cui__win32_visible_border(hwnd);
    return r;
}

static bool cui__win32_set_style(HWND hwnd, int index, LONG_PTR value) {
    SetLastError(0);   /* zero can be the previous style, not an error */
    return SetWindowLongPtrW(hwnd, index, value) != 0 || GetLastError() == 0;
}

/* SetWindowRgn sends position messages synchronously. Don't let a frame drawn
 * from one of those messages try to install the region again. */
static bool cui__win32_set_region(cui__win32 *w, HRGN region) {
    if (w->shape.updating) return false;
    w->shape.updating = true;
    bool applied = SetWindowRgn(w->hwnd, region, FALSE) != 0;
    w->shape.updating = false;
    return applied;
}

/* Full-window glass can paint a duplicate caption even after WM_NCCALCSIZE
 * removed it. Keep WS_DLGFRAME for sizing, but drop the WS_BORDER half of
 * WS_CAPTION. A composition window does not extend its glass this way. */
static LONG_PTR cui__win32_caption_style(LONG_PTR style, bool custom, bool glass) {
    return custom && glass ? style & ~(LONG_PTR)WS_BORDER : style | WS_CAPTION;
}

/* A backdrop change moves the content rectangle: from an ordinary window with
 * frame bands to one that fills its bounds, or back. Relying on WM_NCCALCSIZE
 * leaves DWM recomposing from stale pixels, which flashes and can show stale
 * bars; resize the window instead, keeping the style's sizing metrics and
 * adjusting the outer size by the frame difference that style implies. */

static bool cui__win32_set_backdrop_frame(cui_app *app, bool layered, bool material) {
    cui__win32 *w = cui__w(app);
    HWND hwnd = w->hwnd;
    LONG_PTR style = cui__win32_window_style(w);
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LONG_PTR wanted_style = app->title_bar ? cui__win32_caption_style(style, true, material) : style;
    LONG_PTR wanted_ex = layered ? ex | WS_EX_LAYERED : ex & ~(LONG_PTR)WS_EX_LAYERED;
    if (wanted_style == style && wanted_ex == ex) return true;
    if (w->full.on) {   /* the frame is the window's underneath: change it there */
        cui__plat_set_fullscreen(app, false);
        bool changed = cui__win32_set_backdrop_frame(app, layered, material);
        cui__plat_set_fullscreen(app, true);
        return changed;
    }

    /* DWM recomposes from the old client image. Replay a completed software
     * picture if it still fits; GL already has a front image. Neither path
     * should end or redraw the caller's open UI frame. */
    int width = w->width, height = w->height;
    if (!app->discard_frame && app->sw_pixels && width == app->sw_w && height == app->sw_h)
        cui__plat_present(app, app->sw_pixels, width, height, width * 4);
    else if (!app->discard_frame && !app->sw_pixels && app->presented_once && cui__win32_sw_surface_holds(app, width, height))
        cui__plat_present(app, w->alpha_bits, width, height, width * 4);   /* the renderer drew into the DIB */
    RECT before = cui__win32_frame(app, hwnd), outer;
    if (!GetWindowRect(hwnd, &outer)) return false;
    WINDOWPLACEMENT saved = { .length = sizeof saved };
    bool has_restore_rect = IsZoomed(hwnd) || IsIconic(hwnd);
    if (has_restore_rect && !GetWindowPlacement(hwnd, &saved)) return false;
    if (wanted_style != style && !cui__win32_set_style(hwnd, GWL_STYLE, wanted_style)) return false;
    if (wanted_ex != ex && !cui__win32_set_style(hwnd, GWL_EXSTYLE, wanted_ex)) {
        if (wanted_style != style) (void)cui__win32_set_style(hwnd, GWL_STYLE, style);
        return false;
    }

    /* Keep the client size and position when the surrounding frame comes or goes.
     * If maximized or minimized, adjust the rectangle the window restores to. */
    RECT after = cui__win32_frame(app, hwnd);
    RECT target = has_restore_rect ? saved.rcNormalPosition : outer;
    target.left += after.left - before.left;
    target.top += after.top - before.top;
    target.right += after.right - before.right;
    target.bottom += after.bottom - before.bottom;
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
    bool placement_changed = false;
    if (has_restore_rect) {
        flags |= SWP_NOMOVE | SWP_NOSIZE;
        if (!EqualRect(&target, &saved.rcNormalPosition)) {
            WINDOWPLACEMENT placement = saved;
            placement.rcNormalPosition = target;
            if (!SetWindowPlacement(hwnd, &placement)) goto rollback;
            placement_changed = true;
        }
    }
    if (!layered && w->shape.radius) {
        if (!cui__win32_set_region(w, NULL)) goto rollback;
        w->shape.radius = 0;
    }
    if (!SetWindowPos(hwnd, NULL, target.left, target.top, target.right - target.left, target.bottom - target.top, flags))
        goto rollback;
    if (width != w->width || height != w->height) app->discard_frame = true;
    return true;

rollback:
    /* Best effort if the HWND was destroyed during the transition. */
    if (wanted_style != style) (void)cui__win32_set_style(hwnd, GWL_STYLE, style);
    if (wanted_ex != ex) (void)cui__win32_set_style(hwnd, GWL_EXSTYLE, ex);
    if (placement_changed) (void)SetWindowPlacement(hwnd, &saved);
    (void)SetWindowPos(hwnd, NULL, outer.left, outer.top, outer.right - outer.left, outer.bottom - outer.top, flags);
    if (width != w->width || height != w->height) app->discard_frame = true;
    return false;
}

static bool cui__win32_set_custom_title_bar(cui_app *app, bool custom) {
    cui__win32 *w = cui__w(app);
    HWND hwnd = w->hwnd;
    bool layered = cui__win32_layered(hwnd);
    if (app->desc.custom_titlebar) return false;   /* the app's own custom_titlebar owns the frame */
    if (!custom && layered) return false;
    if (custom == app->title_bar) return true;

    LONG_PTR style = cui__win32_window_style(w);
    bool glass = !w->composition && !layered && app->backdrop.active != CUI_BACKDROP_NONE;
    LONG_PTR wanted = cui__win32_caption_style(style, custom, glass);
    if (w->full.on) {   /* no caption shows now: the window goes back to the new one */
        w->full.style = wanted;
        app->title_bar = custom;
        return true;
    }
    if (wanted != style && !cui__win32_set_style(hwnd, GWL_STYLE, wanted)) return false;

    /* Keep the same outer rectangle and window state; only the client/caption
     * boundary changes. WM_NCCALCSIZE reads title_bar synchronously. */
    int width = w->width, height = w->height;
    app->title_bar = custom;
    UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
    if (SetWindowPos(hwnd, NULL, 0, 0, 0, 0, flags)) {
        /* The caller may still be inside a UI scope. Let it finish, but don't
         * present the frame from the old viewport (also on GDI and OpenGL). */
        if (width != w->width || height != w->height) app->discard_frame = true;
        return true;
    }

    app->title_bar = !custom;
    if (wanted != style) (void)cui__win32_set_style(hwnd, GWL_STYLE, style);
    (void)SetWindowPos(hwnd, NULL, 0, 0, 0, 0, flags);
    if (width != w->width || height != w->height) app->discard_frame = true;
    return false;
}

/* A layered window has no visible native frame. Keep Windows' resize commands,
 * but put their hit targets just inside the content rather than in a wide band. */
static LRESULT cui__win32_layered_hit(HWND hwnd, POINT p) {
    RECT r;
    GetClientRect(hwnd, &r);
    if (!PtInRect(&r, p)) return HTNOWHERE;
    if (IsZoomed(hwnd) || !(GetWindowLongW(hwnd, GWL_STYLE) & WS_THICKFRAME)) return HTCLIENT;
    UINT dpi = cui__win32_dpi(hwnd);
    int x = cui__win32_metric(SM_CXSIZEFRAME, dpi), y = cui__win32_metric(SM_CYSIZEFRAME, dpi);
    int col = p.x < x ? 0 : p.x >= r.right - x ? 2 : 1;
    int row = p.y < y ? 0 : p.y >= r.bottom - y ? 2 : 1;
    static const LRESULT hit[3][3] = {
        { HTTOPLEFT, HTTOP, HTTOPRIGHT }, { HTLEFT, HTCLIENT, HTRIGHT }, { HTBOTTOMLEFT, HTBOTTOM, HTBOTTOMRIGHT }
    };
    return hit[row][col];
}

static bool cui__win32_pointer_over(HWND hwnd) {
    POINT p;
    return GetCursorPos(&p) && WindowFromPoint(p) == hwnd;
}

#define CUI__NC_PRESS_TIMER 0x4E43u   /* "NC" */

/* The press on the maximize button is over: its release was seen. */
static void cui__win32_nc_press_end(HWND hwnd, cui__win32 *w) {
    w->nc_press = false;
    w->nc_done = GetTickCount64();
    KillTimer(hwnd, CUI__NC_PRESS_TIMER);
}

/* CUI_NC_LOG=<file> in the environment appends the messages that take part in a press on the maximize
 * button (and the clock) to that file, so a sequence that goes wrong on a real desktop can be read. Off
 * when the variable is not set; it is looked at once, when the first such message comes. */
static void cui__win32_nc_log(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    static HANDLE file = (HANDLE)(LONG_PTR)-2;
    if (file == (HANDLE)(LONG_PTR)-2) {
        WCHAR path[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"CUI_NC_LOG", path, MAX_PATH);
        file = n && n < MAX_PATH ? CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                                               FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    }
    if (file == INVALID_HANDLE_VALUE) return;
    char line[160];
    int len = snprintf(line, sizeof line, "%llu msg=0x%04x wp=0x%llx lp=0x%llx capture=%d\n", (unsigned long long)GetTickCount64(), msg,
                       (unsigned long long)wp, (unsigned long long)lp, GetCapture() == hwnd);
    DWORD written;
    WriteFile(file, line, (DWORD)len, &written, NULL);
}

/* The pointer at the point of a non-client message, which is in screen pixels. */
static void cui__win32_nc_pointer(cui_app *app, HWND hwnd, LPARAM lp) {
    POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    ScreenToClient(hwnd, &p);
    cui_input_mouse_move(app->ui, (float)p.x / cui__w(app)->scale, (float)p.y / cui__w(app)->scale);
}

/* The messages that differ when Windows doesn't draw the title bar. Returns
 * true with *out set when it handled msg. */
static bool cui__win32_frame_message(cui_app *app, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *out) {
    cui__win32 *w = cui__w(app);
    if (!w || w->scale <= 0) return false;
    if (app->desc.custom_titlebar) return false;   /* the app's own custom_titlebar and hit_test (in cui__win32_proc) answer first */
    bool layered = (msg == WM_NCCALCSIZE || msg == WM_NCHITTEST) && cui__win32_layered(hwnd);
    if (!app->title_bar && !layered) return false;
    if (w->nc_press || msg == WM_NCLBUTTONDOWN || msg == WM_NCLBUTTONUP || msg == WM_NCLBUTTONDBLCLK || msg == WM_NCMOUSELEAVE ||
        (msg >= 0x0241 && msg <= 0x0243 /* WM_NCPOINTERUPDATE, DOWN, UP */))
        cui__win32_nc_log(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_NCACTIVATE:
        if (!wp || !cui__win32_software_glass(app)) return false;
        *out = DefWindowProcW(hwnd, msg, wp, lp);
        /* Activation can overwrite the top edge while the next frame is
         * still pending. Restore the last complete image without drawing. */
        if (app->presented_once && app->sw_pixels && w->hdc &&
            w->width == app->sw_w && w->height == app->sw_h && !IsIconic(hwnd))
            cui__plat_present(app, app->sw_pixels, app->sw_w, app->sw_h, app->sw_w * 4);
        return true;
    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS *p = (WINDOWPOS *)lp;
        if (!IsZoomed(hwnd) || (p->flags & (SWP_NOMOVE | SWP_NOSIZE)) ||
            (GetWindowLongW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return false;
        /* Without WS_CAPTION, Windows can maximize to the full monitor instead
         * of keeping the taskbar clear. Fit the proposed bounds to its work area. */
        RECT target = { p->x, p->y, p->x + p->cx, p->y + p->cy };
        MONITORINFO mi = { .cbSize = sizeof mi };
        if (GetMonitorInfoW(MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST), &mi)) {
            RECT f = cui__win32_frame(app, hwnd);
            p->x = mi.rcWork.left + f.left;
            p->y = mi.rcWork.top - f.bottom;
            p->cx = mi.rcWork.right + f.right - p->x;
            p->cy = mi.rcWork.bottom + f.bottom - p->y;
        }
        return false;   /* DefWindowProc still validates the size */
    }
    case WM_NCCALCSIZE: {
        RECT *r = wp ? &((NCCALCSIZE_PARAMS *)lp)->rgrc[0] : (RECT *)lp;
        if (w->full.on) {
            /* all content */
        } else if (layered) {
            if (IsZoomed(hwnd)) {
                /* Maximized outer bounds still include the resize frame that hangs
                 * off-screen. Use the work area, not that frame, for content. */
                MONITORINFO mi = { .cbSize = sizeof mi };
                RECT work;
                if (GetMonitorInfoW(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), &mi) && IntersectRect(&work, r, &mi.rcWork))
                    *r = work;
            }
        } else {
            RECT f = cui__win32_frame(app, hwnd);
            r->left -= f.left;
            r->right -= f.right;
            r->bottom -= f.bottom;
            r->top += IsZoomed(hwnd) ? f.bottom : -f.top;   /* maximized, the border hangs off the screen */
        }
        *out = 0;
        return true;
    }
    case WM_NCHITTEST: {
        if (w->full.on) { *out = HTCLIENT; return true; }   /* the app's bar neither moves the window nor offers snap layouts */
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (w->composition && !IsZoomed(hwnd) && (GetWindowLongW(hwnd, GWL_STYLE) & WS_THICKFRAME)) {
            RECT r;
            UINT dpi = cui__win32_dpi(hwnd);
            int pad = cui__win32_metric(SM_CXPADDEDBORDER, dpi);
            int x = cui__win32_metric(SM_CXSIZEFRAME, dpi) + pad;
            int y = cui__win32_metric(SM_CYSIZEFRAME, dpi) + pad;
            if (GetWindowRect(hwnd, &r) && PtInRect(&r, p)) {
                int col = p.x < r.left + x ? 0 : p.x >= r.right - x ? 2 : 1;
                int row = p.y < r.top + y ? 0 : p.y >= r.bottom - y ? 2 : 1;
                static const LRESULT hit[3][3] = {
                    { HTTOPLEFT, HTTOP, HTTOPRIGHT }, { HTLEFT, HTCLIENT, HTRIGHT },
                    { HTBOTTOMLEFT, HTBOTTOM, HTBOTTOMRIGHT }
                };
                if (row != 1 || col != 1) { *out = hit[row][col]; return true; }
            }
        }
        ScreenToClient(hwnd, &p);
        *out = layered ? cui__win32_layered_hit(hwnd, p) : DefWindowProcW(hwnd, msg, wp, lp);
        if (*out != HTCLIENT || !app->title_bar) return true;
        /* The top edge sizes the window, as the border above the system's title bar does. */
        if (!layered && !IsZoomed(hwnd) && (GetWindowLongW(hwnd, GWL_STYLE) & WS_THICKFRAME) &&
            p.y < cui__win32_metric(SM_CYSIZEFRAME, cui__win32_dpi(hwnd))) {
            *out = HTTOP;
            return true;
        }
        cui_title_bar_hit hit = cui_title_bar_hit_test(app->ui, (float)p.x / w->scale, (float)p.y / w->scale);
        *out = hit == CUI_TITLE_BAR_CAPTION ? HTCAPTION : hit == CUI_TITLE_BAR_MAXIMIZE ? HTMAXBUTTON : HTCLIENT;
        return true;
    }
    /* Over the maximize button Windows 11 shows its snap layouts, and the pointer arrives as
     * non-client messages. They go to the button as ordinary input; DefWindowProc, which would
     * draw a classic button there, does not see them. */
    case WM_NCMOUSEMOVE: {
        if (wp != HTMAXBUTTON) {
            if (app->ui->mouse_inside) cui_input_mouse_leave(app->ui);   /* over the caption or the border */
            return false;
        }
        TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
        TrackMouseEvent(&tme);
        cui__win32_nc_pointer(app, hwnd, lp);
        *out = 0;
        return true;
    }
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK: case WM_NCLBUTTONUP:
        if (wp != HTMAXBUTTON && !(msg == WM_NCLBUTTONUP && w->nc_press)) return false;
        cui__win32_nc_pointer(app, hwnd, lp);
        if (msg != WM_NCLBUTTONUP) {
            cui_input_mouse_button(app->ui, CUI_MOUSE_LEFT, true);
            /* No SetCapture: Windows 11 owns the pointer over this button (the snap layouts), and a window that
             * takes the capture inside the press gets no release from it (the button stayed pressed, and the
             * next click, with its own release, was the one that counted). Without the capture the release
             * is WM_NCLBUTTONUP while the pointer is over the title bar, WM_LBUTTONUP once it has moved into
             * the content, and neither when it was let go outside the window: for that, a timer runs for
             * the length of a press only and delivers the release it finds missing. */
            w->nc_press = true;
            SetTimer(hwnd, CUI__NC_PRESS_TIMER, 15, NULL);
        } else if (w->nc_press) {
            cui_input_mouse_button(app->ui, CUI_MOUSE_LEFT, false);   /* the click is the button's own: down and up on it */
            cui__win32_nc_press_end(hwnd, w);
        } else if (GetTickCount64() - w->nc_done > 300) {
            /* a release on the button whose press this window never saw (the snap layouts' flyout takes the
             * press): it is the click */
            cui_app_toggle_maximize(app);
        }
        *out = 0;
        return true;
    case WM_LBUTTONUP:   /* the release of a press that began on the maximize button: the press is over, and the message goes on */
        if (w->nc_press) cui__win32_nc_press_end(hwnd, w);
        return false;
    case WM_TIMER:
        if (wp != CUI__NC_PRESS_TIMER) return false;
        *out = 0;
        if (!w->nc_press) { KillTimer(hwnd, CUI__NC_PRESS_TIMER); return true; }
        if (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) return true;
        {   /* the button is up and no release came: it is the release, where the pointer is now */
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
            cui_input_mouse_move(app->ui, (float)p.x / w->scale, (float)p.y / w->scale);
            cui_input_mouse_button(app->ui, CUI_MOUSE_LEFT, false);
            cui__win32_nc_press_end(hwnd, w);
        }
        return true;
    case WM_NCMOUSELEAVE:
        /* a leave that comes inside a press on the maximize button (Windows hands the pointer to the snap
         * layouts on the press) must not take the pointer away before the frame that sees the press: the
         * button would not be under it, and the click lost. The release says where the pointer is. */
        if (w->nc_press) { *out = 0; return true; }
        if (!cui__win32_pointer_over(hwnd)) cui_input_mouse_leave(app->ui);
        return false;
    case WM_MOUSELEAVE:
        if (w->nc_press) { w->tracking = false; *out = 0; return true; }
        if (!cui__win32_pointer_over(hwnd)) return false;
        w->tracking = false;   /* onto the maximize button or the caption: their messages say so */
        *out = 0;
        return true;
    default:
        return false;
    }
}

/* Maximize, minimize and restore play a DWM animation that holds the swap chain: a vsync swap
 * inside it blocks the message loop for the whole animation, about a second. Present without
 * vsync while it runs, so frames keep coming and DWM animates the latest one; the first swap
 * after it puts vsync back (cui__plat_gl_swap). Reported in issue 117. */
static void cui__win32_transition(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->vsync || !w->set_swap_interval) return;
    w->transition_until = cui__plat_now() + 0.32;
    if (!w->swap_fast) { w->set_swap_interval(0); w->swap_fast = true; app->present_fast = true; }
}

/* Puts the window over the whole of the monitor it is on. */
static void cui__win32_cover_monitor(HWND hwnd) {
    MONITORINFO mi = { .cbSize = sizeof mi };
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    RECT r = mi.rcMonitor;
    SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
}

/** Dispatch Win32 window messages and let the app handle WM_CLOSE. */
static LRESULT CALLBACK cui__win32_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    cui_app *app = (cui_app *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!app) {
        if (msg == WM_NCCREATE) {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    cui__win32 *w = cui__w(app);
    cui_ctx *ui = app->ui;
    float s = w ? w->scale : 1.0f;
    LRESULT frame_result;
    if (cui__win32_frame_message(app, hwnd, msg, wp, lp, &frame_result)) return frame_result;
    switch (msg) {
    case WM_CLOSE:
        cui__app_request_close(app);
        return 0;
    case WM_NCCALCSIZE:
        /* custom title bar: the client area takes the whole window. Maximized, Windows
         * places the window past the screen by its frame, so keep that much back. */
        if (app->desc.custom_titlebar && wp) {
            if (IsZoomed(hwnd)) {
                NCCALCSIZE_PARAMS *p = (NCCALCSIZE_PARAMS *)lp;
                int fx = GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                int fy = GetSystemMetrics(SM_CYFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                p->rgrc[0].left += fx; p->rgrc[0].right -= fx;
                p->rgrc[0].top += fy; p->rgrc[0].bottom -= fy;
            }
            return 0;
        }
        break;
    case WM_NCHITTEST:
        if (w && w->full.on) return HTCLIENT;   /* fullscreen: no edges to drag, no caption */
        /* custom title bar: the edges still resize; everything else is the app's */
        if (app->desc.custom_titlebar) {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (!IsZoomed(hwnd) && !app->desc.fixed_size) {
                RECT wr;
                GetWindowRect(hwnd, &wr);
                int b = (int)(6 * s + 0.5f);
                if (app->desc.wide_resize_border) {   /* a system window's sizing border, the corners twice as far */
                    UINT dpi = cui__win32_dpi(hwnd);
                    b = cui__win32_metric(SM_CXSIZEFRAME, dpi) + cui__win32_metric(SM_CXPADDEDBORDER, dpi);
                    int c = 2 * b;
                    bool cl = pt.x < wr.left + c, cr = pt.x >= wr.right - c, ct = pt.y < wr.top + c, cd = pt.y >= wr.bottom - c;
                    bool el = pt.x < wr.left + b, er = pt.x >= wr.right - b, et = pt.y < wr.top + b, ed = pt.y >= wr.bottom - b;
                    if ((et && cl) || (el && ct)) return HTTOPLEFT;
                    if ((et && cr) || (er && ct)) return HTTOPRIGHT;
                    if ((ed && cl) || (el && cd)) return HTBOTTOMLEFT;
                    if ((ed && cr) || (er && cd)) return HTBOTTOMRIGHT;
                }
                bool l = pt.x < wr.left + b, r = pt.x >= wr.right - b, t = pt.y < wr.top + b, d = pt.y >= wr.bottom - b;
                if (t && l) return HTTOPLEFT;
                if (t && r) return HTTOPRIGHT;
                if (d && l) return HTBOTTOMLEFT;
                if (d && r) return HTBOTTOMRIGHT;
                if (t) return HTTOP;
                if (d) return HTBOTTOM;
                if (l) return HTLEFT;
                if (r) return HTRIGHT;
            }
            return cui__win32_hit(app, hwnd, pt, s);
        }
        break;
    case WM_NCMOUSEMOVE:
        /* over the app's caption or buttons the pointer arrives as a non-client message: pass the
         * position on so hover shows, and ask for the matching leave */
        if (app->desc.custom_titlebar && app->desc.hit_test && w) {
            if (!w->tracking) {
                TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
                TrackMouseEvent(&tme);
                w->tracking = true;
            }
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            cui_input_mouse_move(ui, (float)pt.x / s, (float)pt.y / s);
        }
        break;
    case WM_NCMOUSELEAVE:
        if (w) w->tracking = false;
        cui_input_mouse_leave(ui);
        break;
    case WM_NCLBUTTONDOWN:
        /* the buttons are ours to run: the default would track the press and draw its own button */
        if (app->desc.custom_titlebar && app->desc.hit_test && (wp == HTMINBUTTON || wp == HTMAXBUTTON || wp == HTCLOSE)) return 0;
        break;
    case WM_NCLBUTTONUP:
        if (app->desc.custom_titlebar && app->desc.hit_test) {
            if (wp == HTMINBUTTON) { ShowWindow(hwnd, SW_MINIMIZE); return 0; }
            if (wp == HTMAXBUTTON) { ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); return 0; }
            if (wp == HTCLOSE) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0; }
        }
        break;
    case WM_APP + 0x51:
        /* cui_app_drag_window, posted so the move loop runs outside the frame */
        if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
            POINT pt;
            GetCursorPos(&pt);
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(pt.x, pt.y));
        }
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);   /* the move loop ate the release */
        cui_request_redraw(ui);
        return 0;
    case CUI__FS_MSG:
        if (w) {
            w->fs_posted = false;
            cui__win32_fs_apply(app, w);
        }
        return 0;
    case WM_SYSCOMMAND:
        if (w && w->full.on) {
            UINT c = (UINT)(wp & 0xFFF0);
            if (c == SC_MAXIMIZE || c == SC_MOVE || c == SC_SIZE) return 0;   /* fullscreen: not the system's to move or size */
        }
        {   /* the title bar's buttons and double-click, the taskbar: DefWindowProc runs the command */
            UINT cmd = (UINT)wp & 0xFFF0;
            if (cmd == SC_MAXIMIZE || cmd == SC_MINIMIZE || cmd == SC_RESTORE) cui__win32_transition(app);
        }
        break;
    case WM_SIZE:
        if (w && wp != SIZE_MINIMIZED) cui__win32_fs_post(app, w);   /* restored from minimized: a pending fullscreen goes on */
        if (w) {
            w->width = LOWORD(lp);
            w->height = HIWORD(lp);
            if (wp == SIZE_MINIMIZED && app->title_bar) cui_input_mouse_leave(ui);   /* minimized under the pointer, from the app's minimize button */
            cui_request_redraw(ui);
            if (!app->in_frame && w->in_size_move && w->width > 0 && w->height > 0) cui__app_live_frame(app);
        }
        return 0;
    case WM_ENTERSIZEMOVE: if (w) w->in_size_move = true; return 0;
    case WM_EXITSIZEMOVE: if (w) w->in_size_move = false; return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        RECT cr;
        if (app && app->desc.present_exposed_part && app->presented_once && !(w && w->in_size_move) && GetClientRect(hwnd, &cr) &&
            ps.rcPaint.left < ps.rcPaint.right && ps.rcPaint.top < ps.rcPaint.bottom &&
            (ps.rcPaint.left > 0 || ps.rcPaint.top > 0 || ps.rcPaint.right < cr.right || ps.rcPaint.bottom < cr.bottom)) {
            /* a part of the window (a child window's region changed): the next frame shows that part with what changed */
            if (!app->force_part) {
                app->force_rect[0] = ps.rcPaint.left; app->force_rect[1] = ps.rcPaint.top;
                app->force_rect[2] = ps.rcPaint.right; app->force_rect[3] = ps.rcPaint.bottom;
            } else {
                app->force_rect[0] = CUI_MIN(app->force_rect[0], (int)ps.rcPaint.left); app->force_rect[1] = CUI_MIN(app->force_rect[1], (int)ps.rcPaint.top);
                app->force_rect[2] = CUI_MAX(app->force_rect[2], (int)ps.rcPaint.right); app->force_rect[3] = CUI_MAX(app->force_rect[3], (int)ps.rcPaint.bottom);
            }
            app->force_part = true;
        } else if (app) app->force_present = true;   /* software: the next frame shows the whole picture, not only what changed */
        if (w && w->composition) app->force_present = true;   /* also after showing an already drawn hidden window */
        if (!app->in_frame && w && w->in_size_move) cui__app_live_frame(app);
        cui_request_redraw(ui);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DPICHANGED: {
        if (w) w->scale = (float)HIWORD(wp) / 96.0f;
        RECT *r = (RECT *)lp;
        if (w && w->full.on) cui__win32_cover_monitor(hwnd);
        else if (!w || !w->full.leaving)
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        cui_request_redraw(ui);
        return 0;
    }
    case WM_MOVE:
        if (w && app->desc.low_latency_gpu && !IsIconic(hwnd)) {
            HMONITOR m = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            if (w->pace_monitor && m != w->pace_monitor) app->display_changed = true;
            w->pace_monitor = m;
            if (app->display_changed && ui) cui_request_redraw(ui);
        }
        break;
    case WM_POWERBROADCAST:
        if (wp != PBT_APMPOWERSTATUSCHANGE && wp != PBT_APMRESUMEAUTOMATIC) break;
        if (app->desc.low_latency_gpu && ui) {
            app->display_changed = true;
            cui_request_redraw(ui);
        }
        break;
    case WM_DISPLAYCHANGE:   /* another resolution, or a monitor less */
        if (app->desc.low_latency_gpu && ui) {
            app->display_changed = true;
            cui_request_redraw(ui);
        }
        if (w && w->full.on && !IsIconic(hwnd)) cui__win32_cover_monitor(hwnd);
        break;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        if (w && w->full.on) return 0;   /* the monitor's size, also below the app's smallest */
        if (app->title_bar || cui__win32_layered(hwnd)) {
            float tsc = w && w->scale > 0 ? w->scale : cui__win32_window_scale(hwnd);
            RECT f = cui__win32_frame(app, hwnd);
            mm->ptMinTrackSize.x = (LONG)(app->desc.min_width * tsc) + (f.right - f.left);
            mm->ptMinTrackSize.y = (LONG)(app->desc.min_height * tsc) + (f.bottom - f.top);
            return 0;
        }
        float sc = w ? w->scale : cui__win32_window_scale(hwnd);
        RECT r = { 0, 0, (LONG)(app->desc.min_width * sc), (LONG)(app->desc.min_height * sc) };
        if (!app->desc.custom_titlebar) AdjustWindowRectEx(&r, (DWORD)GetWindowLongW(hwnd, GWL_STYLE), FALSE, 0);
        mm->ptMinTrackSize.x = r.right - r.left;
        mm->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_MOUSEMOVE:
        if (w && w->full.on && !w->fs_peek && (int)(short)HIWORD(lp) < CUI__FS_STRIP_PX) {
            w->fs_peek = true;   /* the pointer is on the strip at the top edge: show the chrome */
            cui_request_redraw(ui);
        }
        if (w && !w->tracking) {
            TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            w->tracking = true;
        }
        cui_input_mouse_move(ui, (float)GET_X_LPARAM(lp) / s, (float)GET_Y_LPARAM(lp) / s);
        return 0;
    case WM_MOUSELEAVE:
        if (w) w->tracking = false;
        cui_input_mouse_leave(ui);
        return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
        cui_mouse_button b = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? CUI_MOUSE_LEFT
                           : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? CUI_MOUSE_RIGHT : CUI_MOUSE_MIDDLE;
        cui_input_mouse_move(ui, (float)GET_X_LPARAM(lp) / s, (float)GET_Y_LPARAM(lp) / s);
        cui_input_mouse_button(ui, b, down);
        if (down) SetCapture(hwnd);
        else if (!(wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) ReleaseCapture();
        return 0;
    }
    case WM_MOUSEWHEEL:
        cui__win32_wheel(ui, 0, (float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA);
        return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        POINT pt = { 0, 0 };
        DragQueryPoint(drop, &pt);
        cui__win32_deliver_drop(app, drop, (float)pt.x / s, (float)pt.y / s);
        DragFinish(drop);
        SetForegroundWindow(hwnd);
        return 0;
    }
    case WM_MOUSEHWHEEL:
        cui__win32_wheel(ui, -(float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA, 0);
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        cui_key k = cui__win32_key(wp);
        if (k) cui_input_key(ui, k, down, cui__win32_mods());
        else if (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU || wp == VK_LWIN || wp == VK_RWIN)
            cui_input_key(ui, CUI_KEY_NONE, down, cui__win32_mods());   /* a modifier on its own: releasing Ctrl after a shortcut must register */
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;
        if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) return 0;
        return 0;
    }
    case WM_CHAR: {
        WCHAR c = (WCHAR)wp;
        if (c >= 0xD800 && c <= 0xDBFF) { if (w) w->high_surrogate = c; return 0; }
        uint32_t cp = c;
        if (c >= 0xDC00 && c <= 0xDFFF) {
            if (!w || !w->high_surrogate) return 0;
            cp = 0x10000 + (((uint32_t)w->high_surrogate - 0xD800) << 10) + ((uint32_t)c - 0xDC00);
            w->high_surrogate = 0;
        }
        char buf[8];
        int n = cui__utf8_encode(cp, buf);
        buf[n] = 0;
        cui_input_text(ui, buf);
        return 0;
    }
    /* Text committed in an IME arrives as WM_CHAR, one UTF-16 unit at a time:
     * DefWindowProcW turns the result string of WM_IME_COMPOSITION into
     * WM_IME_CHAR and those into WM_CHAR, so neither is read here. */
    case WM_IME_STARTCOMPOSITION:
        if (w) cui__win32_place_ime(w);
        break;
    case WM_SETFOCUS: case WM_KILLFOCUS: {
        bool focused = msg == WM_SETFOCUS;
        if (focused) {
            if (w) cui__win32_place_ime(w);
        } else if (w && w->sys_caret_h) {
            DestroyCaret();
            w->sys_caret_h = 0;
        }
        cui_input_focus(ui, focused);
        if (app->title_bar && cui__win32_software_glass(app)) {
            /* DWM recomposes the glass as focus changes. Present the whole
             * surface again even if the app drew exactly the same pixels. */
            app->force_present = true;
            cui_request_redraw(ui);
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (w && LOWORD(lp) == HTCLIENT) { SetCursor(w->cursors[w->cursor]); return TRUE; }
        break;
    case WM_SETTINGCHANGE:
        cui__win32_motion(ui);
        if (app->desc.follow_system_theme && lp && lstrcmpW((LPCWSTR)lp, L"ImmersiveColorSet") == 0) {
            int dark = cui__plat_system_dark();
            if (dark >= 0) {
                cui_set_theme(ui, dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
                cui__win32_sync_frame_theme(app);
            }
        }
        break;
    default:
        break;
    }
    /* a worker's message (the app's own, WM_APP and up, such as a wake up) needs a frame: cui_app_pending */
    if (msg >= WM_APP && msg < 0xC000 && msg != WM_APP + 0x51) app->woken = true;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* NOREDIRECTIONBITMAP is a creation-time choice. Don't opt ordinary windows
 * or apps that explicitly requested GL or a GPU renderer into this presenter. */
static bool cui__win32_wants_composition(const cui_app *app) {
    const char *renderer = getenv("CUI_RENDERER");
    return app->backdrop.opt_in && app->desc.renderer != CUI_RENDERER_GPU &&
        (!renderer || (strcmp(renderer, "gpu") && strcmp(renderer, "d3d12"))) &&
        ((renderer && !strcmp(renderer, "software")) ||
         (app->desc.renderer != CUI_RENDERER_OPENGL && (!renderer || strcmp(renderer, "opengl"))));
}

/* cui_app_desc.fit_work_area: a first size (frame included) larger than the work area of the primary monitor, where
 * a window with no place of its own opens, is made smaller to fit, never below the minimum size, and the window is
 * centred in the work area. r is the outer rectangle at `scale`; desc.width and height become the new content size. */
static void cui__win32_fit_work(cui_app *app, DWORD style, float scale, RECT *r, int *left, int *top) {
    MONITORINFO mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    POINT origin = { 0, 0 };
    if (!GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    LONG ww = mi.rcWork.right - mi.rcWork.left, wh = mi.rcWork.bottom - mi.rcWork.top;
    LONG fw = r->right - r->left, fh = r->bottom - r->top;
    if (ww <= 0 || wh <= 0 || (fw <= ww && fh <= wh)) return;
    LONG frame_w = fw - (LONG)(app->desc.width * scale), frame_h = fh - (LONG)(app->desc.height * scale);
    int cw = app->desc.width, ch = app->desc.height;
    if (fw > ww) cw = (int)((float)(ww - frame_w) / scale);
    if (fh > wh) ch = (int)((float)(wh - frame_h) / scale);
    int minw = app->desc.min_width > 0 ? app->desc.min_width : 360, minh = app->desc.min_height > 0 ? app->desc.min_height : 280;
    if (cw < minw) cw = minw;
    if (ch < minh) ch = minh;
    app->desc.width = cw;
    app->desc.height = ch;
    r->left = 0; r->top = 0;
    r->right = (LONG)(cw * scale); r->bottom = (LONG)(ch * scale);
    if (!app->desc.custom_titlebar) AdjustWindowRectEx(r, style, FALSE, 0);
    fw = r->right - r->left; fh = r->bottom - r->top;
    *left = (int)(mi.rcWork.left + (ww > fw ? (ww - fw) / 2 : 0));
    *top = (int)(mi.rcWork.top + (wh > fh ? (wh - fh) / 2 : 0));
}

static void cui__win32_release_surface(cui_app *app) {
    cui__win32_alpha_dib_release(cui__w(app));
}

bool cui__plat_init(cui_app *app) {
    cui__win32_dpi_awareness();
    cui__win32 *w = calloc(1, sizeof *w);
    if (!w) return false;
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    /* No CS_OWNDC: WS_EX_LAYERED (the translucent and always-on blur modes) does not
     * work with it. The window keeps one DC, which is enough for GDI and WGL. */
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = cui__win32_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.lpszClassName = L"CUIWindow";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPEDWINDOW;
    if (app->desc.fixed_size) style &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    float scale = cui__win32_window_scale(NULL);
    /* the app's own custom_titlebar (with hit_test) is the old mechanism and wins over custom_title_bar */
    app->title_bar = app->desc.custom_title_bar && !app->desc.custom_titlebar;   /* from the first WM_NCCALCSIZE on */
    RECT f = { 0, 0, 0, 0 };
    if (!app->desc.custom_titlebar) f = cui__win32_frame_at(app->title_bar, style, 0);
    RECT r = { f.left, f.top, (LONG)(app->desc.width * scale) + f.right, (LONG)(app->desc.height * scale) + f.bottom };
    WCHAR title[256];
    MultiByteToWideChar(CP_UTF8, 0, app->title, -1, title, 256);
    app->plat = w;
    app->wake_tracked = true;   /* WM_APP messages from workers mark the window woken (cui_app_pending) */
    if (app->title_bar) w->scale = scale;   /* the first WM_NCCALCSIZE comes inside CreateWindowExW */
    /* desc.placement also carries desc.x, .y and .has_pos (cui_app_create) */
    const cui_window_placement *pl = app->desc.placement;
    int left = CW_USEDEFAULT, top = CW_USEDEFAULT;
    if (app->desc.fit_work_area && !pl) cui__win32_fit_work(app, style, scale, &r, &left, &top);
    if (pl && pl->has_position) {
        /* only a place whose title bar is on a monitor: one that was unplugged leaves it to Windows.
         * A custom title bar is the top of the content (r has no frame then). */
        LONG bar = app->desc.custom_titlebar ? (LONG)(32 * scale) : 0;
        RECT caption = { pl->x + r.left, pl->y + r.top, pl->x + r.right, pl->y + bar };
        if (app->title_bar) caption.bottom = pl->y + GetSystemMetrics(SM_CYCAPTION);   /* the bar is the content's top */
        if (MonitorFromRect(&caption, MONITOR_DEFAULTTONULL)) { left = caption.left; top = caption.top; }
    }
    if (cui__win32_wants_composition(app)) {
        w->hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, title, style, left, top,
                                  r.right - r.left, r.bottom - r.top, NULL, NULL, inst, app);
        if (w->hwnd) {
            RECT cr = {0};
            int type;
            /* Preserve the old path on systems without Windows 11's material API. */
            if (SUCCEEDED(DwmGetWindowAttribute(w->hwnd, CUI__DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof type)) &&
                GetClientRect(w->hwnd, &cr) && cr.right > 0 && cr.bottom > 0)
                w->composition = cui__win32_comp_create(w->hwnd, cr.right, cr.bottom);
            if (!w->composition) {
                SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
                DestroyWindow(w->hwnd);
                w->hwnd = NULL;
            } else if (app->title_bar) {
                SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            }
        }
    }
    if (!w->hwnd)
        w->hwnd = CreateWindowExW(0, wc.lpszClassName, title, style, left, top, r.right - r.left, r.bottom - r.top,
                                  NULL, NULL, inst, app);
    if (!w->hwnd) { free(w); app->plat = NULL; return false; }
    app->backdrop.software_presenter = w->composition != NULL;
    if (app->desc.custom_titlebar)   /* recompute the client area: no title bar or frame */
        SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    /* files dropped from Explorer arrive as WM_DROPFILES, or through OLE (with the hover before) when asked for */
    if (app->desc.file_hover && cui__win32_dt_register(app, w->hwnd)) w->ole_drop = true;
    else DragAcceptFiles(w->hwnd, TRUE);
    w->scale = cui__win32_window_scale(w->hwnd);
    RECT cr, outer;
    if (app->title_bar) {
        /* the frame without the caption was estimated from system metrics: measure the content
         * the window got and correct the outer size by the difference */
        if (GetClientRect(w->hwnd, &cr) && GetWindowRect(w->hwnd, &outer)) {
            int dx = (int)(app->desc.width * w->scale) - cr.right;
            int dy = (int)(app->desc.height * w->scale) - cr.bottom;
            if (dx || dy)
                SetWindowPos(w->hwnd, NULL, 0, 0, outer.right - outer.left + dx, outer.bottom - outer.top + dy,
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    } else if (w->scale != scale) {
        /* the frame at the DPI of the monitor the window opened on, which a saved place can make
         * another than the primary one (none with a custom title bar) */
        RECT fr = cui__win32_frame(app, w->hwnd);
        int fw = (int)(app->desc.width * w->scale) + (fr.right - fr.left);
        int fh = (int)(app->desc.height * w->scale) + (fr.bottom - fr.top);
        SetWindowPos(w->hwnd, NULL, 0, 0, fw, fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    /* the frame was measured at the primary monitor's DPI: place the content exactly */
    if (left != CW_USEDEFAULT && pl) cui__plat_set_position(app, pl->x, pl->y);
    GetClientRect(w->hwnd, &cr);
    w->width = cr.right; w->height = cr.bottom;
    w->hdc = GetDC(w->hwnd);
    LPCWSTR ids[CUI_CURSOR_COUNT] = { (LPCWSTR)IDC_ARROW, (LPCWSTR)IDC_HAND, (LPCWSTR)IDC_IBEAM, (LPCWSTR)IDC_SIZEWE,
                                      (LPCWSTR)IDC_SIZENS, (LPCWSTR)IDC_SIZEALL, (LPCWSTR)IDC_NO };
    for (int i = 0; i < CUI_CURSOR_COUNT; i++) w->cursors[i] = LoadCursorW(NULL, ids[i]);
    w->frame_dark = -1;
    cui__win32_rounded_frame(app);
    cui__win32_sync_frame_theme(app);
    cui_platform_iface pi;
    memset(&pi, 0, sizeof pi);
    pi.user = app;
    pi.set_clipboard = cui__win32_set_clip;
    pi.get_clipboard = cui__win32_get_clip;
    pi.set_cursor = cui__win32_set_cursor;
    pi.set_text_input_rect = cui__win32_text_input_rect;
    pi.window_frame = cui__app_window_frame;
    pi.window_button = cui__app_window_button;
    cui_set_platform(app->ui, &pi);
    cui__win32_motion(app->ui);
    app->backdrop.apply = cui__win32_set_backdrop;
    app->set_custom_title_bar = cui__win32_set_custom_title_bar;
    app->sw_surface = cui__win32_sw_surface;
    app->release_surface = cui__win32_release_surface;
    return true;
}

/* Activating a new window costs 50 to 80 ms (Windows sets up text input for it), and showing
 * it takes the first picture's place on screen before there is one. So a window opened the
 * usual way is shown when its first picture is ready, without activating, and activated right
 * after that picture is out. One that starts minimized or maximized (a shortcut's setting)
 * is shown now, as Windows says, since that changes its size before the first picture. */
void cui__plat_show(cui_app *app) {
    cui__win32 *w = cui__w(app);
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    GetStartupInfoW(&si);
    WORD how = (si.dwFlags & STARTF_USESHOWWINDOW) ? si.wShowWindow : (WORD)SW_SHOWNORMAL;
    bool plain = how == SW_SHOWNORMAL || how == SW_SHOW || how == SW_SHOWDEFAULT;
    /* a placement saved maximized, or desc.start_maximized (cui_app_create folds it in) */
    const cui_window_placement *pl = app->desc.placement;
    bool maximized = pl && pl->state == CUI_WINDOW_MAXIMIZED;
    if (app->desc.fullscreen) {
        cui__plat_set_fullscreen(app, true);
        if (maximized) {   /* still hidden, the window underneath was not */
            w->full.saved.state = CUI_WINDOW_MAXIMIZED;
            w->full.placement.showCmd = SW_SHOWMAXIMIZED;
        }
        ShowWindow(w->hwnd, SW_SHOW);
    } else if (plain && !maximized) {
        w->instant_show = app->gpu_start != NULL;
        w->show_pending = true;
        return;
    } else {
        ShowWindow(w->hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOWDEFAULT);
    }
    UpdateWindow(w->hwnd);
}

static void cui__win32_show_now(cui__win32 *w) {
    if (!w->show_pending) return;
    w->show_pending = false;
    /* A window fade can keep the already drawn first frame invisible for
     * another 100 ms. Suppress only this window's initial transition. */
    BOOL disabled = TRUE;
    bool changed = w->instant_show &&
        SUCCEEDED(DwmSetWindowAttribute(w->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disabled, sizeof disabled));
    ShowWindow(w->hwnd, SW_SHOWNA);
    if (changed) {
        disabled = FALSE;
        DwmSetWindowAttribute(w->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disabled, sizeof disabled);
    }
}

static void cui__win32_activate(cui__win32 *w) {
    if (GetForegroundWindow() != w->hwnd) SetForegroundWindow(w->hwnd);
}

void cui__plat_shutdown(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w) return;
    cui__w32pace_report();
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);   /* teardown can pump dispatcher messages; no more messages to the app */
    if (w->glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(w->glrc); }
    cui__win32_comp_destroy(w->composition);
    cui__win32_alpha_dib_release(w);
    free(w->scratch);
    w->scratch = NULL;
    if (w->hdc) ReleaseDC(w->hwnd, w->hdc);
    if (w->timer) CloseHandle(w->timer);
    if (w->ole_drop) RevokeDragDrop(w->hwnd);   /* before the window goes: the target points at the app */
    DestroyWindow(w->hwnd);
    free(w);
    app->plat = NULL;
}

void *cui__plat_gl_proc(const char *name) {
    void *p = (void *)wglGetProcAddress(name);
    if (p == NULL || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1) {
        if (!cui__opengl32) cui__opengl32 = LoadLibraryW(L"opengl32.dll");
        p = cui__opengl32 ? (void *)GetProcAddress(cui__opengl32, name) : NULL;
    }
    return p;
}

/* The pixel format OpenGL draws with: 32 bit color with alpha, double buffered. CUI needs no
 * depth or stencil buffer, but ChoosePixelFormat gives one even when none is asked for (24 + 8
 * bits on Intel: 4 bytes a pixel of the window, 7 MB for a 1620 x 1080 window). So the same
 * format without them is taken when the driver has it. With `compose` (an app that opted into
 * backdrops) the format must also compose with DWM and keep the frame's alpha, so a system
 * backdrop shows through the OpenGL surface as it does through the software one. */
static int cui__win32_gl_format(HDC dc, PIXELFORMATDESCRIPTOR *pfd, bool compose) {
    memset(pfd, 0, sizeof *pfd);
    pfd->nSize = sizeof *pfd;
    pfd->nVersion = 1;
    pfd->dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER | (compose ? PFD_SUPPORT_COMPOSITION : 0);
    pfd->iPixelType = PFD_TYPE_RGBA;
    pfd->cColorBits = 32;
    pfd->cAlphaBits = 8;
    pfd->iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(dc, pfd);
    PIXELFORMATDESCRIPTOR c, q;
    if (!pf || !DescribePixelFormat(dc, pf, sizeof c, &c)) return pf;
    *pfd = c;
    if (!c.cDepthBits && !c.cStencilBits) return pf;
    int n = DescribePixelFormat(dc, 1, sizeof q, NULL);
    for (int i = 1; i <= n; i++) {
        if (!DescribePixelFormat(dc, i, sizeof q, &q)) break;
        if (q.dwFlags == c.dwFlags && q.iPixelType == c.iPixelType && q.cColorBits == c.cColorBits && q.cAlphaBits == c.cAlphaBits &&
            q.cAccumBits == c.cAccumBits && q.cAuxBuffers == c.cAuxBuffers && !q.cDepthBits && !q.cStencilBits) {
            *pfd = q;
            return i;
        }
    }
    return pf;
}

/* An OpenGL 3.3 core context for dc (whose pixel format is set), current on this thread. */
static HGLRC cui__win32_gl_context(HDC dc) {
    HGLRC legacy = wglCreateContext(dc);
    if (!legacy) return NULL;
    wglMakeCurrent(dc, legacy);
    PFN_wglCreateContextAttribsARB create = (PFN_wglCreateContextAttribsARB)(void *)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!create) { wglMakeCurrent(NULL, NULL); wglDeleteContext(legacy); return NULL; }
    int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB_, 3, WGL_CONTEXT_MINOR_VERSION_ARB_, 3,
                    WGL_CONTEXT_PROFILE_MASK_ARB_, WGL_CONTEXT_CORE_PROFILE_BIT_ARB_, 0 };
    HGLRC ctx = create(dc, NULL, attrs);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(legacy);
    if (!ctx) return NULL;
    if (!wglMakeCurrent(dc, ctx)) { wglDeleteContext(ctx); return NULL; }
    return ctx;
}

static void cui__win32_swap_interval(bool vsync) {
    PFN_wglSwapIntervalEXT swap = (PFN_wglSwapIntervalEXT)(void *)wglGetProcAddress("wglSwapIntervalEXT");
    cui__w32pace_vsync = vsync;
    if (swap) swap(vsync && !cui__w32pace_get() ? 1 : 0);
}

/* what cui__win32_transition needs: the vsync the app asked for and the swap interval call */
static void cui__win32_note_vsync(cui__win32 *w, bool vsync) {
    w->vsync = vsync;
    w->set_swap_interval = (PFN_wglSwapIntervalEXT)(void *)wglGetProcAddress("wglSwapIntervalEXT");
}

bool cui__plat_gl_create(cui_app *app, bool vsync) {
    cui__win32 *w = cui__w(app);
    PIXELFORMATDESCRIPTOR pfd;
    int pf = cui__win32_gl_format(w->hdc, &pfd, app->backdrop.opt_in);
    if (!pf) return false;
    /* A backdrop needs the frame's alpha. Check the format before SetPixelFormat
     * commits it: a format that cannot compose would leave the software fallback
     * presenting through GDI on a window whose format does not support GDI.
     * With no backdrop yet, remember the answer for a later set_backdrop. */
    w->gl_composed = (pfd.dwFlags & PFD_SUPPORT_COMPOSITION) && pfd.cAlphaBits > 0;
    if (app->backdrop.initial != CUI_BACKDROP_NONE && !w->gl_composed) return false;
    if (!SetPixelFormat(w->hdc, pf, &pfd)) return false;
    HGLRC ctx = cui__win32_gl_context(w->hdc);
    if (!ctx) return false;
    w->glrc = ctx;
    cui__win32_swap_interval(vsync);
    cui__win32_note_vsync(w, vsync);
    return true;
}

/* OpenGL set up on a thread of its own. The context is made for a small hidden window with
 * the pixel format the app's window gets later, the renderer (its shaders) is made and draws
 * once, which is when drivers finish compiling; then the context is let go, and the app's
 * thread takes it for its window (a context works with any window of the same format). */
typedef struct {
    HANDLE thread;
    volatile LONG done;    /* set by the thread when its work is over (it may still be exiting) */
    DWORD app_thread;
    int pf;
    PIXELFORMATDESCRIPTOR pfd;
    HGLRC ctx;
    cui_gl_renderer *gl;
} cui__win32_gl_start;

static DWORD WINAPI cui__win32_gl_thread(LPVOID user) {
    cui__win32_gl_start *s = user;
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = inst;
    wc.lpszClassName = L"CUIGLStart";
    RegisterClassExW(&wc);   /* fails harmlessly when a window made it before */
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, inst, NULL);
    HDC dc = hwnd ? GetDC(hwnd) : NULL;
    s->pf = dc ? cui__win32_gl_format(dc, &s->pfd, false) : 0;
    if (s->pf && SetPixelFormat(dc, s->pf, &s->pfd)) s->ctx = cui__win32_gl_context(dc);
    if (s->ctx) {
        s->gl = cui_gl_create(cui__plat_gl_proc);
        if (s->gl && cui_gl_is_software(s->gl)) {
            /* OpenGL drawn on the CPU: the software renderer, which redraws only what changed, is cheaper */
            cui_gl_destroy(s->gl);
            s->gl = NULL;
        }
        if (s->gl) {
            /* one small draw: drivers compile the shaders for real on the first one */
            cui_vertex v[3];
            memset(v, 0, sizeof v);
            v[1].x = 1; v[2].y = 1;
            uint32_t idx[3] = { 0, 1, 2 };
            cui_draw_cmd cmd;
            memset(&cmd, 0, sizeof cmd);
            cmd.clip.w = 1; cmd.clip.h = 1; cmd.index_count = 3;
            cui_draw_data dd;
            memset(&dd, 0, sizeof dd);
            dd.vertices = v; dd.vertex_count = 3; dd.indices = idx; dd.index_count = 3;
            dd.commands = &cmd; dd.command_count = 1; dd.width_px = 1; dd.height_px = 1;
            cui_gl_render(s->gl, &dd, true);
            void (CUI_GLAPI_WIN32 *finish)(void) = (void (CUI_GLAPI_WIN32 *)(void))cui__plat_gl_proc("glFinish");
            if (finish) finish();
        }
        wglMakeCurrent(NULL, NULL);
        if (!s->gl) { wglDeleteContext(s->ctx); s->ctx = NULL; }
    }
    if (dc) ReleaseDC(hwnd, dc);
    if (hwnd) DestroyWindow(hwnd);
    InterlockedExchange(&s->done, 1);
    PostThreadMessageW(s->app_thread, WM_NULL, 0, 0);   /* wakes the app's loop */
    return 0;
}

bool cui__plat_gl_begin_async(cui_app *app) {
    cui__win32_gl_start *s = calloc(1, sizeof *s);
    if (!s) return false;
    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);   /* this thread has a message queue, for the wake up */
    s->app_thread = GetCurrentThreadId();
    s->thread = CreateThread(NULL, 0, cui__win32_gl_thread, s, 0, NULL);
    if (!s->thread) { free(s); return false; }
    app->gl_start = s;
    return true;
}

bool cui__plat_gl_end_async(cui_app *app, bool wait, bool vsync, cui_gl_renderer **out) {
    cui__win32_gl_start *s = app->gl_start;
    *out = NULL;
    if (!s) return true;
    if (!wait && !InterlockedCompareExchange(&s->done, 0, 0)) return false;
    WaitForSingleObject(s->thread, INFINITE);
    CloseHandle(s->thread);
    cui__win32 *w = cui__w(app);
    if (s->ctx) {
        /* the window has no pixel format yet: software pictures are plain GDI */
        bool ok = w && SetPixelFormat(w->hdc, s->pf, &s->pfd) && wglMakeCurrent(w->hdc, s->ctx);
        if (ok) {
            w->glrc = s->ctx;
            cui__win32_swap_interval(vsync);
            cui__win32_note_vsync(w, vsync);
            *out = s->gl;
        } else {
            wglDeleteContext(s->ctx);   /* frees what the renderer made; its small struct is left (a failure path) */
        }
    }
    free(s);
    app->gl_start = NULL;
    return true;
}

void cui__plat_gl_swap(cui_app *app) {
    cui__win32 *w = cui__w(app);
    bool first = w->show_pending;
    cui__win32_show_now(w);
    if (cui__w32pace_get() && cui__w32pace_stats && !cui__w32pace_swaps) {
        memset(&cui__w32pace_t0, 0, sizeof cui__w32pace_t0);
        cui__w32pace_t0.cbSize = sizeof cui__w32pace_t0;
        cui__w32pace_timing(NULL, &cui__w32pace_t0);
    }
    if (w->swap_fast && cui__plat_now() >= w->transition_until) {   /* the window animation is over: vsync back */
        cui__win32_swap_interval(w->vsync);
        w->swap_fast = false;
        app->present_fast = false;
        cui_request_redraw(app->ui);
    }
    if (cui__win32_is_layered_backdrop(app->backdrop.active)) {
        /* A layered window cannot show the swap chain directly: read the frame
         * back, swap RGBA to BGRA, and hand it to UpdateLayeredWindow in place
         * of the swap. The frame is already premultiplied. */
        const cui_draw_data *dd = cui_get_draw_data(app->ui);
        int width = dd->width_px, height = dd->height_px;
        uint8_t *pixels = width > 0 && height > 0 ? cui__win32_scratch(w, (size_t)width * (size_t)height * 4) : NULL;
        if (pixels) {
            cui_gl_read_pixels(app->gl, width, height, pixels);
            uint8_t *p = pixels;
            for (size_t i = 0, n = (size_t)width * (size_t)height; i < n; i++, p += 4) {
                uint8_t r = p[0];
                p[0] = p[2];
                p[2] = r;
            }
            if (cui__win32_present_layered(app, pixels, width, height, width * 4)) return;
            if (cui__win32_present_layered(app, pixels, width, height, width * 4)) return;   /* one retry after a style change */
        }
    }
    SwapBuffers(w->hdc);
    cui__w32pace_swaps++;
    if (cui__w32pace_stats && cui__w32pace_timing) {   /* the counters only advance for a process that asks */
        DWM_TIMING_INFO t;
        memset(&t, 0, sizeof t);
        t.cbSize = sizeof t;
        cui__w32pace_timing(NULL, &t);
    }
    if (cui__w32pace_mode > 0 && cui__w32pace_vsync) cui__w32pace_wait(w);
    if (first) cui__win32_activate(w);
}

/* A system backdrop needs premultiplied BGRA, including the alpha that
 * SetDIBitsToDevice drops. Keep it in a 32-bit DIB section for presentation. */
static void cui__win32_alpha_dib_release(cui__win32 *w) {
    if (w->alpha_dc) {
        if (w->alpha_old) SelectObject(w->alpha_dc, w->alpha_old);
        DeleteDC(w->alpha_dc);
        w->alpha_dc = NULL;
        w->alpha_old = NULL;
    }
    if (w->alpha_bitmap) { DeleteObject(w->alpha_bitmap); w->alpha_bitmap = NULL; }
    w->alpha_bits = NULL;
    w->alpha_width = w->alpha_height = 0;
}

static bool cui__win32_alpha_dib(cui_app *app, int width, int height) {
    cui__win32 *w = cui__w(app);
    if (w->alpha_dc && w->alpha_bits && w->alpha_width == width && w->alpha_height == height) return true;
    cui__win32_alpha_dib_release(w);   /* a resize needs a surface of the new size */
    BITMAPINFO *bmi = &w->bmi;
    memset(bmi, 0, sizeof *bmi);
    bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi->bmiHeader.biWidth = width;
    bmi->bmiHeader.biHeight = -height;   /* top down */
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = 32;
    bmi->bmiHeader.biCompression = BI_RGB;
    w->alpha_bitmap = CreateDIBSection(w->hdc, bmi, DIB_RGB_COLORS, &w->alpha_bits, NULL, 0);
    if (!w->alpha_bitmap) return false;
    w->alpha_dc = CreateCompatibleDC(w->hdc);
    if (!w->alpha_dc) { DeleteObject(w->alpha_bitmap); w->alpha_bitmap = NULL; w->alpha_bits = NULL; return false; }
    w->alpha_old = SelectObject(w->alpha_dc, w->alpha_bitmap);
    if (!w->alpha_old || w->alpha_old == HGDI_ERROR) {
        DeleteDC(w->alpha_dc);
        w->alpha_dc = NULL;
        DeleteObject(w->alpha_bitmap);
        w->alpha_bitmap = NULL;
        w->alpha_bits = NULL;
        return false;
    }
    w->alpha_width = width;
    w->alpha_height = height;
    return true;
}

static void cui__win32_present_alpha(cui_app *app, const void *bgra, int width, int height, int stride) {
    cui__win32 *w = cui__w(app);
    if (!cui__win32_alpha_dib(app, width, height)) return;
    memcpy(w->alpha_bits, bgra, (size_t)stride * (size_t)height);
    /* Replace the glass frame, including transparent pixels, in one copy. A
     * clear followed by a blend lets DWM pick up the blank frame in between. */
    BitBlt(w->hdc, 0, 0, width, height, w->alpha_dc, 0, 0, SRCCOPY);
    GdiFlush();   /* complete the copy before the next frame writes alpha_bits */
}

static uint8_t *cui__win32_scratch(cui__win32 *w, size_t size) {
    if (w->scratch_size < size) {
        free(w->scratch);
        w->scratch = malloc(size);
        w->scratch_size = w->scratch ? size : 0;
    }
    return w->scratch;
}

static bool cui__win32_layered_geometry(cui__win32 *w, int *ox, int *oy, int *ww, int *wh) {
    RECT wr;
    POINT client = { 0, 0 };
    if (!GetWindowRect(w->hwnd, &wr) || !ClientToScreen(w->hwnd, &client)) return false;
    *ox = client.x - wr.left;
    *oy = client.y - wr.top;
    *ww = wr.right - wr.left;
    *wh = wr.bottom - wr.top;
    return *ww > 0 && *wh > 0;
}

/* Source-over a premultiplied pixel on a layered DIB pixel. */
static void cui__win32_blend_pixel(uint32_t *dst, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    uint32_t inv = 255 - a;
    uint32_t d = *dst;
    uint32_t dr = r + (((d >> 16) & 0xFF) * inv) / 255;
    uint32_t dg = g + (((d >> 8) & 0xFF) * inv) / 255;
    uint32_t db = b + ((d & 0xFF) * inv) / 255;
    uint32_t da = a + (((d >> 24) & 0xFF) * inv) / 255;
    *dst = (da << 24) | (dr << 16) | (dg << 8) | db;
}

/* Clip the HWND itself, not just the bitmap: the blur behind a layered window
 * can cover pixels even where its bitmap is transparent. Use the same row
 * insets for the window region and the one-pixel outline. */
static void cui__win32_layered_shape(cui__win32 *w, int width, int height, bool maximized) {
    if (w->shape.updating) return;
    int radius = maximized ? 0 : CUI_MIN((int)lroundf(CUI__WIN32_CORNER_DIP * w->scale), CUI__WIN32_MAX_CORNER);
    radius = CUI_MIN(radius, (CUI_MIN(width, height) - 1) / 2);
    if (radius == w->shape.radius && (!radius || (width == w->shape.width && height == w->shape.height))) return;
    if (!radius) {
        if (cui__win32_set_region(w, NULL)) w->shape.radius = 0;
        return;
    }

    struct {
        RGNDATAHEADER header;
        RECT runs[2 * CUI__WIN32_MAX_CORNER + 1];
    } region;
    for (int y = 0; y < radius; y++) {
        float dy = (float)radius - (float)y - 0.5f;
        int x = (int)ceilf((float)radius - sqrtf((float)(radius * radius) - dy * dy) - 0.5f);
        region.runs[y] = (RECT){ x, y, width - x, y + 1 };
        region.runs[2 * radius - y] = (RECT){ x, height - 1 - y, width - x, height - y };
    }
    region.runs[radius] = (RECT){ 0, radius, width, height - radius };
    DWORD count = (DWORD)(2 * radius + 1);
    DWORD bytes = count * sizeof(RECT);
    region.header = (RGNDATAHEADER){ sizeof region.header, RDH_RECTANGLES, count, bytes, { 0, 0, width, height } };
    HRGN clip = ExtCreateRegion(NULL, sizeof region.header + bytes, (const RGNDATA *)&region);
    if (!clip) return;
    if (!cui__win32_set_region(w, clip)) { DeleteObject(clip); return; }
    w->shape.width = width;
    w->shape.height = height;
    w->shape.radius = radius;
    for (int y = 0; y < radius; y++) w->shape.inset[y] = region.runs[y].left;
}

static int cui__win32_layered_inset(const cui__win32 *w, int y, int height) {
    int dist = CUI_MIN(y, height - 1 - y);
    return dist < w->shape.radius ? w->shape.inset[dist] : 0;
}

static void cui__win32_layered_outline(cui_app *app, uint32_t *bits, int width, int height) {
    cui__win32 *w = cui__w(app);
    cui_color line = app->ui->theme.colors[CUI_TOKEN_BORDER];
    uint32_t a = 0x60, r = line.r * a / 255, g = line.g * a / 255, b = line.b * a / 255;
    int half = (width + 1) / 2;
    for (int y = 0; y < height; y++) {
        int x = cui__win32_layered_inset(w, y, height), end = half;
        if (y > 0 && y < height - 1) {
            int adjacent = CUI_MAX(cui__win32_layered_inset(w, y - 1, height), cui__win32_layered_inset(w, y + 1, height));
            end = CUI_MIN(half, CUI_MAX(x + 1, adjacent));
        }
        uint32_t *row = bits + (size_t)y * (size_t)width;
        for (; x < end; x++) {
            int opposite = width - 1 - x;
            cui__win32_blend_pixel(&row[x], r, g, b, a);
            if (opposite != x) cui__win32_blend_pixel(&row[opposite], r, g, b, a);
        }
    }
}

/* A layered window has no painted non-client area or system shadow. The frame
 * is drawn edge-to-edge, with just a thin outline in the normal state. */
static bool cui__win32_present_layered(cui_app *app, const void *bgra, int width, int height, int stride) {
    cui__win32 *w = cui__w(app);
    int ox, oy, ww, wh;
    if (IsIconic(w->hwnd) || !cui__win32_layered_geometry(w, &ox, &oy, &ww, &wh)) return false;
    bool maximized = IsZoomed(w->hwnd) || w->full.on;   /* square corners, no outline */
    cui__win32_layered_shape(w, ww, wh, maximized);
    if (!cui__win32_alpha_dib(app, ww, wh)) return false;
    uint32_t *bits = w->alpha_bits;
    if (ox || oy || width != ww || height != wh)
        memset(bits, 0, (size_t)ww * (size_t)wh * 4);   /* margins off the work area, or a stale frame during live resize */
    int sx = ox < 0 ? -ox : 0, sy = oy < 0 ? -oy : 0;
    int dx = ox < 0 ? 0 : ox, dy = oy < 0 ? 0 : oy;
    int cw = width - sx, ch = height - sy;
    if (cw > ww - dx) cw = ww - dx;
    if (ch > wh - dy) ch = wh - dy;
    if (cw > 0 && ch > 0) {
        for (int y = 0; y < ch; y++) {
            uint32_t *row = bits + (size_t)(dy + y) * (size_t)ww + dx;
            memcpy(row, (const uint8_t *)bgra + (size_t)(sy + y) * (size_t)stride + (size_t)sx * 4, (size_t)cw * 4);
            /* Alpha zero passes mouse input through a layered window. Keep the
             * clear client pixels clickable without filling the margins. */
            for (int x = 0; x < cw; x++) if ((row[x] >> 24) == 0) row[x] = 0x01000000;
        }
    }
    if (!maximized) cui__win32_layered_outline(app, bits, ww, wh);
    POINT src = { 0, 0 };
    SIZE size = { ww, wh };
    BLENDFUNCTION blend;
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    return UpdateLayeredWindow(w->hwnd, NULL, NULL, &size, w->alpha_dc, &src, 0, &blend, ULW_ALPHA) != FALSE;
}

void cui__plat_present(cui_app *app, const void *bgra, int width, int height, int stride) {
    cui__win32 *w = cui__w(app);
    bool first = w->show_pending;
    if (w->composition) {
        if (width != w->width || height != w->height || IsIconic(w->hwnd)) return;
        UINT dpi = cui__win32_dpi(w->hwnd);
        int radius = MulDiv(CUI__WIN32_CORNER_DIP, dpi ? (int)dpi : 96, 96) - cui__win32_visible_border(w->hwnd);
        if (IsZoomed(w->hwnd) || w->full.on) radius = 0;
        if (!cui__win32_comp_present(w->composition, bgra, width, height, stride,
                                     CUI_MAX(0, CUI_MIN(radius, CUI__WIN32_MAX_CORNER)), app->title_bar)) {
            app->force_present = true;
            if (!w->composition_retry) cui_request_redraw(app->ui);
            w->composition_retry = true;
            return;
        }
        w->composition_retry = false;
        if (!cui__win32_comp_update_blur(w->composition)) {
            (void)cui_app_set_backdrop(app, CUI_BACKDROP_NONE);
        } else if (app->backdrop.pending == CUI_BACKDROP_BLUR_ALWAYS && cui__win32_comp_blur_attached(w->composition)) {
            app->backdrop.pending = CUI_BACKDROP_NONE;
            cui__app_set_applied_backdrop(app, CUI_BACKDROP_BLUR_ALWAYS);
        }
        cui__win32_show_now(w);   /* a window shown with its first picture: this one is drawn */
        if (first) cui__win32_activate(w);
        return;
    }
    if (cui__win32_is_layered_backdrop(app->backdrop.active)) {
        if (!cui__win32_present_layered(app, bgra, width, height, stride))
            (void)cui__win32_present_layered(app, bgra, width, height, stride);   /* one retry: the first frame can race the style change */
        cui__win32_show_now(w);
        if (first) cui__win32_activate(w);
        return;
    }
    cui__win32_show_now(w);
    if (app->backdrop.active != CUI_BACKDROP_NONE) {   /* a DWM material shows through the frame's alpha */
        cui__win32_present_alpha(app, bgra, width, height, stride);
        if (first) cui__win32_activate(w);
        return;
    }
    if (cui__win32_alpha_dib(app, width, height)) {
        if (bgra != w->alpha_bits) {
            if (stride == width * 4) memcpy(w->alpha_bits, bgra, (size_t)stride * (size_t)height);
            else {
                const uint8_t *src = bgra;
                uint8_t *dst = w->alpha_bits;
                for (int y = 0; y < height; y++) memcpy(dst + (size_t)y * (size_t)width * 4, src + (size_t)y * (size_t)stride, (size_t)width * 4);
            }
        }
        BitBlt(w->hdc, 0, 0, width, height, w->alpha_dc, 0, 0, SRCCOPY);
        GdiFlush();   /* GDI may batch the copy; the next frame draws straight into alpha_bits */
        return;
    }
    BITMAPINFO *bmi = &w->bmi;
    memset(bmi, 0, sizeof *bmi);
    bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi->bmiHeader.biWidth = stride / 4;
    bmi->bmiHeader.biHeight = -height;   /* top down */
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = 32;
    bmi->bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(w->hdc, 0, 0, (DWORD)width, (DWORD)height, 0, 0, 0, (UINT)height, bgra, bmi, DIB_RGB_COLORS);
    if (first) cui__win32_activate(w);
}

void cui__plat_metrics(cui_app *app, float *wpt, float *hpt, float *scale, int *fb_w, int *fb_h) {
    cui__win32 *w = cui__w(app);
    *scale = w->scale;
    *fb_w = w->width; *fb_h = w->height;
    *wpt = (float)w->width / w->scale;
    *hpt = (float)w->height / w->scale;
}

void cui__plat_set_title(cui_app *app, const char *title) {
    WCHAR buf[512];
    MultiByteToWideChar(CP_UTF8, 0, title, -1, buf, 512);
    SetWindowTextW(cui__w(app)->hwnd, buf);
}

void cui__plat_set_size(cui_app *app, int width, int height) {
    cui__win32 *w = cui__w(app);
    if (app->title_bar || cui__win32_layered(w->hwnd)) {
        RECT f = cui__win32_frame(app, w->hwnd);
        int fw = (int)(width * w->scale) + (f.right - f.left), fh = (int)(height * w->scale) + (f.bottom - f.top);
        SetWindowPos(w->hwnd, NULL, 0, 0, fw, fh, SWP_NOMOVE | SWP_NOZORDER);
        return;
    }
    RECT r = { 0, 0, (LONG)(width * w->scale), (LONG)(height * w->scale) };
    if (!app->desc.custom_titlebar) AdjustWindowRectEx(&r, (DWORD)GetWindowLongW(w->hwnd, GWL_STYLE), FALSE, 0);
    SetWindowPos(w->hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
}

void *cui__plat_native(cui_app *app) { return cui__w(app)->hwnd; }
void *cui__plat_native_display(cui_app *app) { (void)app; return NULL; }

void cui__plat_wake(cui_app *app) {
    PostMessageW(cui__w(app)->hwnd, CUI__WAKE_MSG, 0, 0);
}

bool cui__plat_window_op(cui_app *app, int op) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hwnd) return false;
    switch (op) {
    case 2: return PostMessageW(w->hwnd, WM_APP + 0x51, 0, 0) != 0;
    case 4: return app->desc.custom_titlebar;
    default: return false;
    }
}

void cui__plat_wait(cui_app *app, double timeout) {
    cui__win32_sync_frame_theme(app);
    if (timeout != 0) {
        /* QS_ALLINPUT without QS_RAWINPUT: CUI does not register for raw input, and Wine
         * leaves that bit set, which made every wait return at once */
        DWORD mask = QS_KEY | QS_MOUSE | QS_POSTMESSAGE | QS_TIMER | QS_PAINT | QS_SENDMESSAGE | QS_HOTKEY | QS_ALLPOSTMESSAGE;
        cui__win32 *w = cui__w(app);
        if (timeout > 0 && !w->timer) {
            /* a plain timed wait rounds up to the 15.6 ms system tick, which turns 60 Hz pacing into 30 to 50 */
            PFN_CreateWaitableTimerExW cwt = (PFN_CreateWaitableTimerExW)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateWaitableTimerExW");
            if (cwt) w->timer = cwt(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
            if (!w->timer) w->timer = CreateWaitableTimerW(NULL, TRUE, NULL);
        }
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(timeout * 1e7);   /* relative, in 100 ns */
        if (timeout > 0 && w->timer && SetWaitableTimer(w->timer, &due, 0, NULL, NULL, FALSE))
            MsgWaitForMultipleObjectsEx(1, &w->timer, INFINITE, mask, MWMO_INPUTAVAILABLE);
        else
            MsgWaitForMultipleObjectsEx(0, NULL, timeout < 0 ? INFINITE : (DWORD)(timeout * 1000.0 + 0.5), mask, MWMO_INPUTAVAILABLE);
    }
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { app->running = false; break; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static void *cui__win32_sw_surface(cui_app *app, int width, int height, int *stride) {
    cui__win32 *w = app ? cui__w(app) : NULL;
    if (!w || w->composition || app->backdrop.active != CUI_BACKDROP_NONE || width <= 0 || height <= 0)
        return NULL;
    if (!cui__win32_alpha_dib(app, width, height)) return NULL;
    if (stride) *stride = width * 4;
    return w->alpha_bits;
}

/* True when the software renderer draws into the DIB section, which then holds the last
 * complete frame: the window is opaque, software rendered, and the DIB has its size. */
static bool cui__win32_sw_surface_holds(cui_app *app, int width, int height) {
    cui__win32 *w = cui__w(app);
    return w && app->software && !app->gl && !app->gpu && !w->composition && app->backdrop.active == CUI_BACKDROP_NONE &&
           w->alpha_dc && w->alpha_bits && w->alpha_width == width && w->alpha_height == height;
}

bool cui__plat_present_part(cui_app *app, const void *bgra, int width, int height, int stride, int x, int y, int pw, int ph) {
    cui__win32 *w = cui__w(app);
    if (!w || w->show_pending || w->composition || cui__win32_is_layered_backdrop(app->backdrop.active)) return false;
    if (x < 0) { pw += x; x = 0; }
    if (y < 0) { ph += y; y = 0; }
    if (x + pw > width) pw = width - x;
    if (y + ph > height) ph = height - y;
    if (pw <= 0 || ph <= 0) return true;
    if (!w->alpha_dc || !w->alpha_bits || w->alpha_width != width || w->alpha_height != height) return false;
    if (bgra != w->alpha_bits) {
        const uint8_t *src = bgra;
        uint8_t *dst = w->alpha_bits;
        size_t row_bytes = (size_t)pw * 4;
        size_t dst_stride = (size_t)width * 4;
        for (int r = 0; r < ph; r++) {
            size_t sy = (size_t)(y + r);
            memcpy(dst + sy * dst_stride + (size_t)x * 4, src + sy * (size_t)stride + (size_t)x * 4, row_bytes);
        }
    }
    BitBlt(w->hdc, x, y, pw, ph, w->alpha_dc, x, y, SRCCOPY);
    GdiFlush();   /* as in cui__plat_present: the next frame writes alpha_bits */
    return true;
}

double cui__plat_refresh_hz(cui_app *app) {
    /* DWM reports the primary display. A window moved to another output
     * needs that output's current mode, even when both have the same DPI. */
    if (app->desc.low_latency_gpu) {
        cui__win32 *w = cui__w(app);
        w->pace_monitor = MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi = { .cbSize = sizeof mi };
        DEVMODEW mode = { .dmSize = sizeof mode };
        if (GetMonitorInfoW(w->pace_monitor, (MONITORINFO *)&mi) && !(mi.dwFlags & MONITORINFOF_PRIMARY) &&
            EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency >= 24)
            return mode.dmDisplayFrequency;
    }
    /* the compositor's rate is the real one (a 75 Hz panel reported 60 through VREFRESH) */
    cui__w32pace_get();
    if (cui__w32pace_timing) {
        DWM_TIMING_INFO t;
        memset(&t, 0, sizeof t);
        t.cbSize = sizeof t;
        if (SUCCEEDED(cui__w32pace_timing(NULL, &t)) && t.rateRefresh.uiDenominator && t.rateRefresh.uiNumerator)
            return (double)t.rateRefresh.uiNumerator / (double)t.rateRefresh.uiDenominator;
    }
    return GetDeviceCaps(cui__w(app)->hdc, VREFRESH);   /* 0 or 1 means the hardware default: unknown */
}

void cui__plat_gl_release(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w->glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(w->glrc); w->glrc = NULL; }
}

void cui__plat_maximize(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w && w->hwnd) { cui__win32_transition(app); ShowWindow(w->hwnd, SW_SHOWMAXIMIZED); }
}

void cui__plat_minimize(cui_app *app) { cui__win32_transition(app); ShowWindow(cui__w(app)->hwnd, SW_MINIMIZE); }
void cui__plat_restore(cui_app *app) { cui__win32_transition(app); ShowWindow(cui__w(app)->hwnd, SW_RESTORE); }

cui_window_state cui__plat_window_state(cui_app *app) {
    HWND hwnd = cui__w(app)->hwnd;
    return IsIconic(hwnd) ? CUI_WINDOW_MINIMIZED : IsZoomed(hwnd) ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
}

/* Window placements are in workspace coordinates: screen coordinates less the taskbars along
 * the top and the left of the window's monitor. This is that offset for a monitor. */
static POINT cui__win32_work_offset(HMONITOR monitor) {
    POINT o = { 0, 0 };
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(monitor, &mi)) {
        o.x = mi.rcWork.left - mi.rcMonitor.left;
        o.y = mi.rcWork.top - mi.rcMonitor.top;
    }
    return o;
}

typedef struct cui__win32_workspace_search {
    RECT workspace;     /* the rectangle in workspace coordinates */
    POINT offset;
    bool found;
} cui__win32_workspace_search;

/* Takes the monitor that a workspace rectangle lands on when converted with that monitor's own
 * offset: the monitor itself cannot be read from workspace coordinates. */
static BOOL CALLBACK cui__win32_workspace_monitor(HMONITOR monitor, HDC dc, LPRECT bounds, LPARAM data) {
    (void)dc; (void)bounds;
    cui__win32_workspace_search *search = (cui__win32_workspace_search *)data;
    POINT o = cui__win32_work_offset(monitor);
    RECT screen = search->workspace;
    OffsetRect(&screen, o.x, o.y);
    if (MonitorFromRect(&screen, MONITOR_DEFAULTTONEAREST) != monitor) return TRUE;
    search->offset = o;
    search->found = true;
    return FALSE;
}

/* The offset from workspace to screen coordinates for a rectangle in workspace coordinates. */
static POINT cui__win32_workspace_offset(const RECT *workspace) {
    cui__win32_workspace_search search;
    memset(&search, 0, sizeof search);
    search.workspace = *workspace;
    EnumDisplayMonitors(NULL, NULL, cui__win32_workspace_monitor, (LPARAM)&search);
    return search.found ? search.offset : cui__win32_work_offset(MonitorFromRect(workspace, MONITOR_DEFAULTTONEAREST));
}

void cui__plat_set_position(cui_app *app, int x, int y) {
    HWND hwnd = cui__w(app)->hwnd;
    RECT f = cui__win32_frame(app, hwnd);
    if (!IsIconic(hwnd) && !IsZoomed(hwnd)) {
        SetWindowPos(hwnd, NULL, x + f.left, y + f.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return;
    }
    /* move the normal rectangle: the window keeps its state and goes there when restored */
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    if (!GetWindowPlacement(hwnd, &wp)) return;
    RECT r = wp.rcNormalPosition;
    RECT moved = { x + f.left, y + f.top, x + f.left + (r.right - r.left), y + f.top + (r.bottom - r.top) };
    POINT o = cui__win32_work_offset(MonitorFromRect(&moved, MONITOR_DEFAULTTONEAREST));
    OffsetRect(&moved, -o.x, -o.y);
    wp.rcNormalPosition = moved;
    wp.showCmd = IsIconic(hwnd) ? SW_SHOWMINNOACTIVE : SW_SHOWMAXIMIZED;
    SetWindowPlacement(hwnd, &wp);
}

/* What fullscreen takes from the window's style. WS_MAXIMIZE goes too: a maximized window would be
 * fitted to the work area again. The system menu and the minimize box stay, for the taskbar. */
#define CUI__WIN32_FRAME_STYLE ((LONG_PTR)(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX))

/* Fullscreen is a window without a frame that covers its monitor; Windows then keeps the taskbar
 * behind it. The display's mode stays. */
void cui__plat_set_fullscreen(cui_app *app, bool on) {
    cui__w(app)->fs_want = on;
    cui__win32 *w = cui__w(app);
    HWND hwnd = w->hwnd;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (on) {
        WINDOWPLACEMENT placement = { .length = sizeof placement };
        if (!GetWindowPlacement(hwnd, &placement)) return;
        cui__plat_placement(app, &w->full.saved);
        placement.flags = 0;
        placement.showCmd = IsZoomed(hwnd) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        w->fs_was_max = IsZoomed(hwnd) && GetWindowRect(hwnd, &w->fs_max_rect);
        w->full.placement = placement;
        w->full.style = style;
        w->full.on = true;   /* the messages below ask for it */
        cui__win32_transition(app);
        (void)cui__win32_set_style(hwnd, GWL_STYLE, style & ~(CUI__WIN32_FRAME_STYLE | (LONG_PTR)WS_MAXIMIZE));
        cui__win32_cover_monitor(hwnd);
    } else {
        w->full.on = false;
        w->fs_peek = false;
        w->full.leaving = true;
        cui__win32_transition(app);
        (void)cui__win32_set_style(hwnd, GWL_STYLE, (style & ~CUI__WIN32_FRAME_STYLE) | (w->full.style & CUI__WIN32_FRAME_STYLE));
        if (IsIconic(hwnd)) {
            w->full.placement.showCmd = SW_SHOWMINNOACTIVE;
            w->full.placement.flags = w->fs_was_max ? WPF_RESTORETOMAXIMIZED : 0;
        } else if (w->fs_was_max && IsWindowVisible(hwnd)) {
            /* Restore the maximized rectangle directly, without a flash at the normal size. */
            SetWindowLongPtrW(hwnd, GWL_STYLE, GetWindowLongPtrW(hwnd, GWL_STYLE) | WS_MAXIMIZE);
            SetWindowPos(hwnd, NULL, w->fs_max_rect.left, w->fs_max_rect.top, w->fs_max_rect.right - w->fs_max_rect.left,
                         w->fs_max_rect.bottom - w->fs_max_rect.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        } else if (!IsWindowVisible(hwnd)) w->full.placement.showCmd = SW_HIDE;
        SetWindowPlacement(hwnd, &w->full.placement);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        w->full.leaving = false;
    }
    app->force_present = true;
    cui_request_redraw(app->ui);
}

bool cui__plat_is_fullscreen(cui_app *app) { return cui__w(app)->full.on; }

void cui__plat_placement(cui_app *app, cui_window_placement *out) {
    cui__win32 *w = cui__w(app);
    if (w->full.on) { *out = w->full.saved; return; }
    /* the normal rectangle, which also outlasts a snap to half the screen, as Windows' own
     * windows remember it */
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    if (!GetWindowPlacement(w->hwnd, &wp)) return;
    RECT r = wp.rcNormalPosition, f = cui__win32_frame(app, w->hwnd);
    POINT o = cui__win32_workspace_offset(&r);
    out->x = r.left + o.x - f.left;
    out->y = r.top + o.y - f.top;
    out->width = (int)((float)(r.right - r.left - (f.right - f.left)) / w->scale + 0.5f);
    out->height = (int)((float)(r.bottom - r.top - (f.bottom - f.top)) / w->scale + 0.5f);
    out->has_position = true;
    bool maximized = IsZoomed(w->hwnd) || (IsIconic(w->hwnd) && (wp.flags & WPF_RESTORETOMAXIMIZED));
    out->state = maximized ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
}

bool cui__plat_position(cui_app *app, int *x, int *y) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hwnd) return false;
    if (IsIconic(w->hwnd)) {   /* a minimized window sits far off screen: report where it comes back to */
        cui_window_placement p;
        memset(&p, 0, sizeof p);
        cui__plat_placement(app, &p);
        if (!p.has_position) return false;
        *x = p.x;
        *y = p.y;
        return true;
    }
    POINT o = { 0, 0 };   /* the content's corner, also for a hidden or maximized window */
    if (!ClientToScreen(w->hwnd, &o)) return false;
    *x = (int)o.x;
    *y = (int)o.y;
    return true;
}

/* ---- the caret and idle frames (cui_app.h) ---- */

float cui__plat_caret_blink(void) {
    DWORD ms = 0;
    if (GetCaretBlinkTime() == INFINITE) return -1.0f;   /* the system's caret does not blink */
    if (SystemParametersInfoW(0x2022 /* SPI_GETCARETTIMEOUT */, 0, &ms, 0) && ms > 0 && ms < 0x7fffffffu) return (float)ms / 1000.0f;
    return 5.0f;
}

typedef LRESULT (CALLBACK *cui__subproc)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
typedef BOOL (WINAPI *cui__setsub_fn)(HWND, cui__subproc, UINT_PTR, DWORD_PTR);
typedef BOOL (WINAPI *cui__remsub_fn)(HWND, cui__subproc, UINT_PTR);
typedef LRESULT (WINAPI *cui__defsub_fn)(HWND, UINT, WPARAM, LPARAM);
#define CUI__IDLE_SUBCLASS_ID 0x43554946u   /* "CUIF" */

static cui__defsub_fn cui__defsub;

static LRESULT CALLBACK cui__win32_idle_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    (void)id;
    cui__win32 *w = (cui__win32 *)ref;
    /* questions that change nothing (a child window asks for the cursor and the hit test as the pointer crosses it; screen
     * readers and the taskbar ask for text, icons and objects; WM_SYSTIMER, 0x118, is the system's own timer for the system caret
     * and Text Services, which show up at rest with a focused text field and draw nothing of ours) bring no frame; everything
     * else does. WM_NCACTIVATE is one more: DefWindowProc sends it to itself after a WM_SYSTIMER (seen with wParam 0, while the
     * window kept the focus), and a real change of activation also sends WM_ACTIVATE, which counts) */
    if (msg != WM_SETCURSOR && msg != WM_NCHITTEST && msg != WM_GETOBJECT && msg != WM_GETTEXT && msg != WM_GETTEXTLENGTH && msg != WM_GETICON &&
        msg != WM_NCACTIVATE && msg != 0x0118 /* WM_SYSTIMER */)
        w->idle_own = true;
    return cui__defsub(hwnd, msg, wp, lp);
}

bool cui__plat_frames_on_change(cui_app *app, bool on) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hwnd) return false;
    HMODULE cc = LoadLibraryW(L"comctl32.dll");
    cui__setsub_fn setsub = cc ? (cui__setsub_fn)(void *)GetProcAddress(cc, "SetWindowSubclass") : NULL;
    cui__remsub_fn remsub = cc ? (cui__remsub_fn)(void *)GetProcAddress(cc, "RemoveWindowSubclass") : NULL;
    cui__defsub = cc ? (cui__defsub_fn)(void *)GetProcAddress(cc, "DefSubclassProc") : NULL;
    if (!setsub || !remsub || !cui__defsub) return false;
    if (!on) {
        if (w->idle_on) remsub(w->hwnd, cui__win32_idle_proc, CUI__IDLE_SUBCLASS_ID);
        w->idle_on = false;
        return true;
    }
    if (w->idle_on) remsub(w->hwnd, cui__win32_idle_proc, CUI__IDLE_SUBCLASS_ID);   /* again: to the front */
    w->idle_on = setsub(w->hwnd, cui__win32_idle_proc, CUI__IDLE_SUBCLASS_ID, (DWORD_PTR)w) != 0;
    return w->idle_on;
}

void cui__plat_arm(cui_app *app) {
    cui__win32 *w = cui__w(app);
    w->idle_own = false;
    w->idle_waiting = true;
}

bool cui__plat_frame_due(cui_app *app) {
    cui__win32 *w = cui__w(app);
    w->idle_waiting = false;
    if (!w->idle_on || w->idle_own || cui_app_pending(app)) return true;
    w->idle_skipped++;
    return false;
}

void cui__plat_request_frame(cui_app *app) { cui__w(app)->idle_own = true; }
long cui__plat_frames_skipped(cui_app *app) { return cui__w(app)->idle_skipped; }

static struct {
    cui_app *app;
    UINT_PTR id;
    void (*tick)(void *);
    void *user;
} cui__sched;

static void CALLBACK cui__win32_sched_proc(HWND hwnd, UINT msg, UINT_PTR id, DWORD t) {
    (void)hwnd; (void)msg; (void)t;
    KillTimer(NULL, id);
    if (id != cui__sched.id) return;
    cui__sched.id = 0;
    cui__win32 *w = cui__w(cui__sched.app);
    if (!w->idle_waiting || !w->idle_on) { w->idle_own = true; return; }   /* another message loop's: the next frame runs it */
    if (cui__sched.tick) cui__sched.tick(cui__sched.user);
}

bool cui__plat_schedule(cui_app *app, int64_t ms, void (*tick)(void *), void *user) {
    cui__win32 *w = cui__w(app);
    if (!w) return false;
    cui__sched.app = app;
    cui__sched.tick = tick;
    cui__sched.user = user;
    if (cui__sched.id) { KillTimer(NULL, cui__sched.id); cui__sched.id = 0; }
    if (ms < 0) return true;
    UINT d = ms > 0x7fffffff ? 0x7fffffffu : (UINT)ms;
    if (d < USER_TIMER_MINIMUM) d = USER_TIMER_MINIMUM;
    cui__sched.id = SetTimer(NULL, 0, d, cui__win32_sched_proc);
    return cui__sched.id != 0;
}

/* ---- fullscreen (cui_app.h) ---- */

static void cui__win32_fs_apply(cui_app *app, cui__win32 *w) {
    bool was = w->full.on;
    if (w->fs_want && !w->full.on && !IsIconic(w->hwnd)) cui__plat_set_fullscreen(app, true);
    else if (!w->fs_want && w->full.on) cui__plat_set_fullscreen(app, false);
    if (was != w->full.on && app->desc.rounded_frame && app->desc.custom_titlebar && !w->outline_failed) {
        DWORD pref = w->full.on ? 1 : 2;   /* full screen square (DWMWCP_DONOTROUND), round again after */
        DwmSetWindowAttribute(w->hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof pref);
    }
}

static void cui__win32_fs_post(cui_app *app, cui__win32 *w) {
    (void)app;
    if (w->fs_want != w->full.on && !w->fs_posted && !(w->fs_want && IsIconic(w->hwnd)))
        w->fs_posted = PostMessageW(w->hwnd, CUI__FS_MSG, 0, 0) != 0;
}

bool cui__plat_request_fullscreen(cui_app *app, bool on) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hwnd) return false;
    w->fs_want = on;
    if (on && !w->full.on && IsIconic(w->hwnd)) return false;   /* comes when restored (WM_SIZE) if still wanted */
    cui__win32_fs_post(app, w);
    cui_request_redraw(app->ui);
    return true;
}


float cui__plat_fullscreen_strip(cui_app *app) {
    cui__win32 *w = cui__w(app);
    return w && w->full.on && w->scale > 0 ? (float)CUI__FS_STRIP_PX / w->scale : 0;
}

void cui__plat_fullscreen_end_peek(cui_app *app) { cui__w(app)->fs_peek = false; }

bool cui__plat_fullscreen_peek(cui_app *app, float chrome_h, bool hold) {
    cui__win32 *w = cui__w(app);
    w->fs_hold = hold;
    if (!w->fs_peek) return false;
    if (!w->full.on) { w->fs_peek = false; return false; }
    POINT pt;
    RECT wr;
    if (w->fs_sim) pt = w->fs_sim_pt;
    else GetCursorPos(&pt);
    /* no mouse messages reach us once the pointer is over a child window, so while the chrome is shown (only then) a short
     * timer looks where the pointer is: the chrome goes when it is below its height or outside the window and nothing holds it */
    if (!hold && GetWindowRect(w->hwnd, &wr) && (pt.y - wr.top > (LONG)(chrome_h * w->scale + 0.5f) || pt.y < wr.top || pt.x < wr.left ||
                                                   pt.x >= wr.right || pt.y >= wr.bottom)) {
        w->fs_peek = false;
        return false;
    }
    cui_request_wakeup(app->ui, 0.1f);
    return true;
}

void cui__plat_fullscreen_sim_pointer(cui_app *app, bool on, int sx, int sy, int cx, int cy) {
    cui__win32 *w = cui__w(app);
    if (!on) { w->fs_sim = false; cui_request_redraw(app->ui); return; }
    w->fs_sim = true;
    w->fs_sim_pt.x = sx;
    w->fs_sim_pt.y = sy;
    SendMessageW(w->hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(cx, cy));
    cui_request_redraw(app->ui);
}
