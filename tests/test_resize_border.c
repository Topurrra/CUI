/* cui_app_desc.wide_resize_border and rounded_frame (Windows, with custom_titlebar). The window is asked what is under
 * points near its edges (WM_NCHITTEST, as the system asks): with wide_resize_border the band that resizes is the system's
 * sizing border (SM_CXSIZEFRAME + SM_CXPADDEDBORDER at the window's DPI) and the corners reach twice as far; without it,
 * the 6-point band of before, answer for answer. rounded_frame asks DWM for round corners and an outline; read back where
 * DWM reports them (Windows 11). Opens hidden windows only. */
#include <cui/cui_app.h>

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef HRESULT (WINAPI *dwm_get_fn)(HWND, DWORD, PVOID, DWORD);
typedef int (WINAPI *metric_fn)(int, UINT);
typedef UINT (WINAPI *dpi_fn)(HWND);

static HWND g_hwnd;
static RECT g_wr;

static LRESULT hit(int x, int y) {
    return SendMessageW(g_hwnd, WM_NCHITTEST, 0, MAKELPARAM(g_wr.left + x, g_wr.top + y));
}

static cui_app *open_window(bool wide, bool rounded) {
    cui_app *app = cui_app_create(&(cui_app_desc){ .title = "CUI resize border test", .width = 500, .height = 360,
                                                   .hidden = true, .custom_titlebar = true, .continuous = true,
                                                   .wide_resize_border = wide, .rounded_frame = rounded });
    if (!app) return NULL;
    for (int i = 0; i < 2 && cui_app_frame(app); i++) cui_text(cui_app_ui(app), "edges");
    g_hwnd = (HWND)cui_app_native_window(app);
    GetWindowRect(g_hwnd, &g_wr);
    return app;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    cui_app *app = open_window(true, true);
    if (!app) { printf("skip: no window\n"); return 0; }
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    metric_fn metric = (metric_fn)(void *)GetProcAddress(user32, "GetSystemMetricsForDpi");
    dpi_fn dpi_of = (dpi_fn)(void *)GetProcAddress(user32, "GetDpiForWindow");
    UINT dpi = dpi_of ? dpi_of(g_hwnd) : 96;
    int b = metric ? metric(SM_CXSIZEFRAME, dpi) + metric(SM_CXPADDEDBORDER, dpi)
                   : GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
    int w = g_wr.right - g_wr.left, h = g_wr.bottom - g_wr.top, mx = w / 2, my = h / 2;
    printf("window %d x %d px at %u dpi, sizing border %d px\n", w, h, dpi, b);
    CHECK(b >= 6);

    /* wide: each edge's band is b pixels, inside it resizes, past it is the app's */
    CHECK(hit(0, my) == HTLEFT && hit(b - 1, my) == HTLEFT && hit(b, my) == HTCLIENT);
    CHECK(hit(w - 1, my) == HTRIGHT && hit(w - b, my) == HTRIGHT && hit(w - b - 1, my) == HTCLIENT);
    CHECK(hit(mx, 0) == HTTOP && hit(mx, b - 1) == HTTOP && hit(mx, b) == HTCLIENT);
    CHECK(hit(mx, h - 1) == HTBOTTOM && hit(mx, h - b) == HTBOTTOM && hit(mx, h - b - 1) == HTCLIENT);
    /* the corners reach 2b along both edges */
    CHECK(hit(2 * b - 1, 1) == HTTOPLEFT && hit(2 * b, 1) == HTTOP);
    CHECK(hit(1, 2 * b - 1) == HTTOPLEFT && hit(1, 2 * b) == HTLEFT);
    CHECK(hit(w - 2 * b, 1) == HTTOPRIGHT && hit(w - 2 * b - 1, 1) == HTTOP);
    CHECK(hit(w - 2, 2 * b - 1) == HTTOPRIGHT && hit(w - 2, 2 * b) == HTRIGHT);
    CHECK(hit(2 * b - 1, h - 2) == HTBOTTOMLEFT && hit(1, h - 2 * b) == HTBOTTOMLEFT && hit(1, h - 2 * b - 1) == HTLEFT);
    CHECK(hit(w - 2 * b, h - 2) == HTBOTTOMRIGHT && hit(w - 2, h - 2 * b) == HTBOTTOMRIGHT && hit(w - 2 * b - 1, h - 2) == HTBOTTOM);
    CHECK(hit(2 * b, 2 * b) == HTCLIENT);   /* just inside the corner: the app's */

    /* rounded_frame: read back what DWM keeps (Windows 11 reports both; older systems refuse, and so did the set) */
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    dwm_get_fn get = dwm ? (dwm_get_fn)(void *)GetProcAddress(dwm, "DwmGetWindowAttribute") : NULL;
    DWORD corner = 0xFFFF;
    COLORREF outline = 0xFFFFFFFF;
    HRESULT hc = get ? get(g_hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof corner) : E_FAIL;
    HRESULT ho = get ? get(g_hwnd, 34 /* DWMWA_BORDER_COLOR */, &outline, sizeof outline) : E_FAIL;
    printf("rounded_frame: corner preference %s %lu, outline %s #%06lX\n", SUCCEEDED(hc) ? "reads" : "not readable",
           (unsigned long)corner, SUCCEEDED(ho) ? "reads" : "not readable", (unsigned long)outline);
    if (SUCCEEDED(hc)) CHECK(corner == 2);   /* DWMWCP_ROUND */
    if (SUCCEEDED(ho)) {
        int r = GetRValue(outline), g = GetGValue(outline), bl = GetBValue(outline);
        CHECK(outline != 0xFFFFFFFF && r == g && g == bl);   /* a gray */
    }
    cui_app_destroy(app);

    /* without the options: the 6-point band of before and the system's corners */
    app = open_window(false, false);
    CHECK(app != NULL);
    if (app) {
        float s = cui_dpi_scale(cui_app_ui(app));
        int old = (int)(6 * s + 0.5f);
        w = g_wr.right - g_wr.left; h = g_wr.bottom - g_wr.top; mx = w / 2; my = h / 2;
        CHECK(hit(old - 1, my) == HTLEFT && hit(old, my) == HTCLIENT);
        CHECK(hit(w - old, my) == HTRIGHT && hit(w - old - 1, my) == HTCLIENT);
        CHECK(hit(mx, old - 1) == HTTOP && hit(mx, old) == HTCLIENT);
        CHECK(hit(mx, h - old) == HTBOTTOM && hit(mx, h - old - 1) == HTCLIENT);
        CHECK(hit(old - 1, old - 1) == HTTOPLEFT && hit(old, 1) == HTTOP && hit(1, old) == HTLEFT);
        corner = 0xFFFF;
        if (get && SUCCEEDED(get(g_hwnd, 33, &corner, sizeof corner))) CHECK(corner == 0);   /* DWMWCP_DEFAULT: untouched */
        cui_app_destroy(app);
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
#else
int main(void) { printf("skip: Windows only\n"); return 0; }
#endif
