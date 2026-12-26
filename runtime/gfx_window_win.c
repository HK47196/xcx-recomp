// The Win32 back end of the window (gfx_wsys.h): the window and its message loop on a thread of their own, F11
// fullscreen, the settings XCX_WINDOW_SIZE and XCX_FULLSCREEN (window, borderless or fullscreen), the monitor's refresh
// rate, focus, the screen saver, the Vulkan surface.
// The swapchain and the present are gfx_present.c's. The in-game menu's keyboard and mouse come from the window
// procedure (ui/menu_win.cpp), and so do the game's (input_win.c).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "cfg.h"
#include "coop_couch.h"
#include "flight.h"
#include "fs.h"
#include "gfx.h"
#include "gfx_wsys.h"
#include "input.h"
#include "input_win.h"
#include "nvn_api.h"
#include "ui/menu.h"
#include "vk.h"
#include "platform/platform.h"
#include <vulkan/vulkan_win32.h>

// ---- window state
static HWND g_hwnd;
static PlatEvent g_wnd_ready;   // manual-reset: the window thread made the window or gave up
static int g_wnd_failed;
static int g_background;                   // XCX_BACKGROUND_WINDOW: the window stays behind the user's windows
static int g_fs_pending;                   // window thread: XCX_FULLSCREEN waits for the first activation
static volatile int32_t g_mode;            // the GFX_ mode the window is in (the window thread writes, presents read)
static int g_last_full = GFX_BORDERLESS;   // window thread: the mode F11 goes to from a window

HWND gfx_window_handle(void) { return g_hwnd; }

int gfx_window_vk_extensions(const char **out, int max) {
    if (max < 2) return 0;
    out[0] = VK_KHR_SURFACE_EXTENSION_NAME;
    out[1] = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
    return 2;
}

int gfx_window_vk_presentable(VkInstance inst, VkPhysicalDevice pd, uint32_t family) {
    (void)inst;
    return vkGetPhysicalDeviceWin32PresentationSupportKHR(pd, family) != VK_FALSE;
}

// ---- window thread
#define WND_STYLE WS_OVERLAPPEDWINDOW
#define WM_APP_SETTINGS (WM_APP + 1)
#define WM_APP_FULLSCREEN (WM_APP + 2)   // a full mode setting, held back until the window is first activated
#define WM_APP_FOCUS (WM_APP + 4)   // split screen: the other half to the front; wParam 1: it asked for that
#define WM_APP_PROBE_DISPLAY (WM_APP + 3)   // --probe-window: the window thread's own execution state request

static WINDOWPLACEMENT g_saved_place = {sizeof g_saved_place};   // the window behind fullscreen (window thread)

// The full modes drop the frame's caption, borders and maximise box. They keep WS_SYSMENU and WS_MINIMIZEBOX, which
// draw nothing without a caption, so a click on the taskbar button and Win+Down still minimise the game.
#define FRAME_BITS (WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX)
static int is_fullscreen(HWND h) { return !(GetWindowLongW(h, GWL_STYLE) & WS_CAPTION); }

#define cfg_window_size gfx_cfg_window_size

// The swapchain's VK_EXT_full_screen_exclusive request for the mode the window is in. Borderless disallows exclusive
// fullscreen, so the desktop keeps composing the window and the taskbar, Alt+Tab and notifications come up over it.
// Fullscreen allows it: the driver may hand the monitor to the swapchain, at the desktop's mode. A window leaves the
// choice to the driver, as before the modes existed.
static VkSurfaceFullScreenExclusiveInfoEXT g_fse = {.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};

const void *wsys_swapchain_next(void) {
    VkCtx *c = vk_ctx();
    int mode = plat_cas32(&g_mode, 0, 0);
    if (!c || !c->has_full_screen_exclusive || mode == GFX_WINDOWED) return NULL;
    g_fse.fullScreenExclusive =
        mode == GFX_BORDERLESS ? VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT : VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT;
    return &g_fse;
}

int gfx_window_mode(void) { return plat_cas32(&g_mode, 0, 0); }

// Window thread: the window takes mode. Borderless and Fullscreen are a frameless window over the whole monitor, Window
// the saved window. Between the two full modes only the swapchain changes (the dirty mark); a size change reaches it
// through WM_SIZE. A background window (test runs) keeps its place behind the user's windows and takes no focus.
static void set_mode(HWND h, int mode) {
    LONG style = GetWindowLongW(h, GWL_STYLE);
    int was = gfx_window_mode();
    input_cursor_suspend(1);
    if (mode != GFX_WINDOWED && !is_fullscreen(h)) {
        MONITORINFO mi = {sizeof mi};
        if (!GetWindowPlacement(h, &g_saved_place) ||
            !GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            input_cursor_suspend(0);
            return;
        }
        SetWindowLongW(h, GWL_STYLE, (style & ~FRAME_BITS) | WS_POPUP);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED | (g_background ? SWP_NOZORDER | SWP_NOACTIVATE : 0));
    } else if (mode == GFX_WINDOWED && is_fullscreen(h)) {
        SetWindowLongW(h, GWL_STYLE, (style & ~WS_POPUP) | WND_STYLE);
        if (g_background) g_saved_place.showCmd = SW_SHOWNOACTIVATE;
        SetWindowPlacement(h, &g_saved_place);
        SetWindowPos(h, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED |
                         (g_background ? SWP_NOACTIVATE : 0));
    }
    input_cursor_suspend(0);
    plat_xchg32(&g_mode, mode);
    if (mode != GFX_WINDOWED) g_last_full = mode;
    if (mode != was) {
        gfx_window_mark_dirty();   // the next swapchain carries the mode's request, also when the size stayed
        rt_log("gfx: window mode %s",
               mode == GFX_BORDERLESS ? "borderless" : mode == GFX_FULLSCREEN ? "fullscreen" : "window");
    }
}

// Window thread: a frameless window over the top or bottom half of a monitor (two games on one screen): the monitor the
// first game was on when the player was added.
static void set_split(HWND h) {
    int x, y;
    const char *at = getenv("XCX_COUCH_AT");
    HMONITOR mon = at && sscanf(at, "%d,%d", &x, &y) == 2 ? MonitorFromPoint((POINT){x, y}, MONITOR_DEFAULTTONEAREST)
                                                          : MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof mi};
    if (!GetMonitorInfoW(mon, &mi)) return;
    RECT r = mi.rcMonitor;
    LONG my = (r.top + r.bottom) / 2;
    if (coop_couch_guest()) r.top = my;
    else r.bottom = my;
    SetWindowLongW(h, GWL_STYLE, (GetWindowLongW(h, GWL_STYLE) & ~FRAME_BITS) | WS_POPUP);
    // over the taskbar from the start when either half is in front (split_topmost): this one may open beside the other
    // without coming to the front itself
    const int front = GetForegroundWindow() == h || gfx_window_other_half() == 2;
    SetWindowPos(h, front ? HWND_TOPMOST : HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | (g_background ? SWP_NOZORDER : 0));
    plat_xchg32(&g_mode, GFX_BORDERLESS);
    gfx_window_mark_dirty();
    rt_log("gfx: window split: %s half, %ldx%ld at %ld,%ld", coop_couch_guest() ? "bottom" : "top", r.right - r.left,
           r.bottom - r.top, r.left, r.top);
}

int gfx_window_can_split(void) { return 1; }

// The other half of the split screen, NULL when it has no window. The second player's window carries the process of the
// first game as a property: other games may run on this computer.
#define COUCH_PROP L"XCXCouchFirst"
typedef struct { DWORD first; HWND found; } OtherHalf;
static BOOL CALLBACK other_half_is(HWND h, LPARAM arg) {
    OtherHalf *o = (OtherHalf *)arg;
    WCHAR name[32];
    if (h == g_hwnd || !GetClassNameW(h, name, 32) || wcscmp(name, L"XCXRecompWindow")) return TRUE;
    DWORD pid = 0;
    if (o->first) GetWindowThreadProcessId(h, &pid);
    if (o->first ? pid != o->first : (DWORD)(ULONG_PTR)GetPropW(h, COUCH_PROP) != GetCurrentProcessId()) return TRUE;
    o->found = h;
    return FALSE;
}
static HWND other_half(void) {
    if (!coop_couch_half()) return NULL;
    OtherHalf o = {.first = coop_couch_first()};
    EnumWindows(other_half_is, (LPARAM)&o);
    return o.found;
}

// The desktop itself, in front after a click on it or Win+D: behind it a window would be out of sight.
static int is_desktop(HWND h) {
    WCHAR name[16];
    if (h == GetShellWindow()) return 1;
    return GetClassNameW(h, name, 16) && (!wcscmp(name, L"WorkerW") || !wcscmp(name, L"Progman"));
}

// Window thread, as this half gains or loses the front to a window of thread `to`. Windows keeps the taskbar over a
// window that does not cover the whole monitor, so both halves are topmost while either is in front.
static void split_topmost(HWND h, int in, DWORD to) {
    if (g_background) return;
    HWND other = other_half();
    if (!in && other && to == GetWindowThreadProcessId(other, NULL)) return;   // the other half does this itself
    const UINT keep = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    HWND after = in ? HWND_TOPMOST : HWND_NOTOPMOST;
    SetWindowPos(h, after, 0, 0, 0, 0, keep);
    if (other) SetWindowPos(other, after, 0, 0, 0, 0, keep | SWP_ASYNCWINDOWPOS);
    // no longer topmost puts a window over all the others: both go behind the one that came to the front
    HWND now = in ? NULL : GetForegroundWindow();
    if (!now || now == h || now == other || is_desktop(now) || GetWindowLongW(now, GWL_EXSTYLE) & WS_EX_TOPMOST) return;
    SetWindowPos(h, now, 0, 0, 0, 0, keep);
    if (other) SetWindowPos(other, now, 0, 0, 0, 0, keep | SWP_ASYNCWINDOWPOS);
}

// On the window thread. The process in front may put another one there. `asked`: the other half wants it either way.
static void give_focus(HWND h, int asked) {
    if (g_background || GetForegroundWindow() != h) return;
    if (!asked && (menu_is_open() || !coop_couch_gives_focus())) return;
    HWND other = other_half();
    if (other && IsHungAppWindow(other)) return;
    if (!other) {
        rt_log("couch: the other half has no window: the keyboard stays here");
        return;
    }
    int ok = SetForegroundWindow(other) != 0;
    rt_log("couch: the keyboard goes to the other half%s%s", asked ? ", which asked for it" : "", ok ? "" : ": refused");
}

int gfx_window_other_half(void) {
    HWND other = other_half();
    return !other || IsHungAppWindow(other) ? 0 : other == GetForegroundWindow() ? 2 : 1;
}

void gfx_window_give_focus(void) {
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_FOCUS, 0, 0);
}

void gfx_window_ask_focus(void) {
    HWND other = g_background ? NULL : other_half();
    if (other) PostMessageW(other, WM_APP_FOCUS, 1, 0);
}

// The window size and mode last taken from the settings (window thread). apply_settings acts on a change of either
// value only, so a window resized by hand keeps its size when another setting changes.
static char g_applied_size[32];
static int g_applied_mode;

static void note_applied(void) {
    snprintf(g_applied_size, sizeof g_applied_size, "%s", cfg_value("XCX_WINDOW_SIZE"));
    g_applied_mode = gfx_cfg_window_mode();
}

// Window thread: the window takes the size and mode of the settings when they changed. In a full mode the size goes
// into the placement restored when the window comes back.
static void apply_settings(HWND h) {
    if (coop_couch_half()) return;   // a half of the split screen keeps its place
    int size_changed = strcmp(cfg_value("XCX_WINDOW_SIZE"), g_applied_size) != 0, mode = gfx_cfg_window_mode(),
        mode_changed = mode != g_applied_mode;
    note_applied();
    if (size_changed) {
        int cw, ch;
        cfg_window_size(&cw, &ch);
        RECT r = {0, 0, cw, ch};
        AdjustWindowRect(&r, WND_STYLE, FALSE);
        if (is_fullscreen(h)) {
            RECT *n = &g_saved_place.rcNormalPosition;
            n->right = n->left + (r.right - r.left);
            n->bottom = n->top + (r.bottom - r.top);
        } else {
            RECT have;
            if (GetClientRect(h, &have) && (have.right != cw || have.bottom != ch)) {
                if (IsZoomed(h)) ShowWindow(h, SW_RESTORE);
                SetWindowPos(h, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    }
    if (mode_changed && mode != gfx_window_mode()) set_mode(h, mode);
}

void gfx_window_apply_settings(void) {
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_SETTINGS, 0, 0);
}


void gfx_window_request_close(void) {
    if (g_hwnd) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

// ---- refresh rate of the window's monitor (XCX_FPS_LIMIT=display), measured when the window opens, lands on another
// monitor or the display mode changes (gfx_window_set_refresh keeps it). QueryDisplayConfig gives the exact rational
// rate (59.94, 143.998); EnumDisplaySettings' whole hertz is the fallback.
static HMONITOR g_rate_mon;

static double monitor_rate_hz(HMONITOR mon) {
    MONITORINFOEXW mi = {.cbSize = sizeof mi};
    if (!GetMonitorInfoW(mon, (MONITORINFO *)&mi)) return 0;
    double hz = 0;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np && nm) {
        DISPLAYCONFIG_PATH_INFO *paths = calloc(np, sizeof *paths);
        DISPLAYCONFIG_MODE_INFO *modes = calloc(nm, sizeof *modes);
        if (paths && modes && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL) == ERROR_SUCCESS)
            for (UINT32 i = 0; i < np && !hz; i++) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {.header = {.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                                                                   .size = sizeof src,
                                                                   .adapterId = paths[i].sourceInfo.adapterId,
                                                                   .id = paths[i].sourceInfo.id}};
                DISPLAYCONFIG_RATIONAL r = paths[i].targetInfo.refreshRate;
                if (DisplayConfigGetDeviceInfo(&src.header) == ERROR_SUCCESS && !wcscmp(src.viewGdiDeviceName, mi.szDevice) &&
                    r.Denominator)
                    hz = (double)r.Numerator / r.Denominator;
            }
        free(paths);
        free(modes);
    }
    DEVMODEW dm = {.dmSize = sizeof dm};
    if (!hz && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
        hz = dm.dmDisplayFrequency;   // 0 and 1 mean the hardware default
    return hz;
}

// Window thread. force: the display mode changed, measure even on the same monitor.
static void refresh_rate_update(HWND h, int force) {
    HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY);
    if (!force && mon == g_rate_mon) return;
    g_rate_mon = mon;
    gfx_window_set_refresh(monitor_rate_hz(mon));
}

int gfx_window_monitor_size(int *w, int *h) {
    MONITORINFO mi = {sizeof mi};
    if (!g_hwnd || !GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return 0;
    *w = mi.rcMonitor.right - mi.rcMonitor.left;
    *h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    return 1;
}

int gfx_window_monitor_at(int *x, int *y) {
    MONITORINFO mi = {sizeof mi};
    if (!g_hwnd || !GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return 0;
    *x = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
    *y = (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2;
    return 1;
}

// Controller input is not activity to Windows, so a player on a pad met the screen saver and the display's power off
// (issue #79). While the game has the focus, the window thread asks Windows to keep the display on; out of focus Windows
// may blank the screen as usual. The request belongs to the thread that makes it, so this runs on
// the window thread (the window procedure). The split screen's first game asks for as long as it runs: either half is
// played on a controller with any window in front.
static void hold_display(int on) {
    on |= coop_couch_split();
    if (!SetThreadExecutionState(on ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS))
        rt_log("gfx: SetThreadExecutionState failed");
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    LRESULT input_res;
    if (input_window_msg(h, m, w, l, &input_res)) return input_res;
    if (menu_window_msg(h, m, w, l, &input_res)) return input_res;
    switch (m) {
    case WM_KEYDOWN:
        // F11: a window goes to the full mode it was last in (Borderless at first), a full mode back to the window.
        // Not Alt+Enter: Enter is the Plus button (input_win.c).
        if (w == VK_F11 && !(l & (1 << 30)) && !coop_couch_half()) {   // bit 30: auto-repeat
            set_mode(h, gfx_window_mode() == GFX_WINDOWED ? g_last_full : GFX_WINDOWED);
            // the menu shows it; the next start keeps it
            cfg_set("XCX_FULLSCREEN", gfx_window_mode_value(gfx_window_mode()));
            cfg_save();
            note_applied();   // what cfg_get reads now (the environment may still override it)
        }
        break;
    case WM_APP_SETTINGS:
        apply_settings(h);
        return 0;
    case WM_APP_FOCUS:
        give_focus(h, w == 1);
        return 0;
    case WM_MOUSEACTIVATE:   // a click on the controller player's half leaves the keyboard with the other half; from
                             // another program it comes to the front here, and give_focus passes it on
        if (!g_background && !menu_is_open() && gfx_window_other_half() == 2 && coop_couch_gives_focus())
            return MA_NOACTIVATEANDEAT;
        break;
    case WM_APP_PROBE_DISPLAY: {   // read by replacing it, then put back
        EXECUTION_STATE s = SetThreadExecutionState(ES_CONTINUOUS);
        SetThreadExecutionState(s);
        return s;
    }
    case WM_APP_FULLSCREEN:
        if (gfx_cfg_window_mode() != GFX_WINDOWED && gfx_window_mode() == GFX_WINDOWED) set_mode(h, gfx_cfg_window_mode());
        return 0;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) gfx_window_mark_dirty();
        refresh_rate_update(h, 0);
        return 0;
    case WM_EXITSIZEMOVE:   // dragged onto another monitor
        refresh_rate_update(h, 0);
        break;
    case WM_DISPLAYCHANGE:
        refresh_rate_update(h, 1);
        break;
    case WM_SYSCOMMAND:   // the screen saver and the display's power off ask the foreground window first
        if (((w & 0xfff0) == SC_SCREENSAVE || (w & 0xfff0) == SC_MONITORPOWER) && gfx_window_focused()) return 0;
        break;
    case WM_ACTIVATEAPP: {
        int in = w != 0;
        gfx_window_focus_changed(in);
        hold_display(in);
        if (coop_couch_half()) {
            rt_log("couch: this half %s", in ? "is in front" : "left the front");
            split_topmost(h, in, (DWORD)l);
        }
        if (in && g_fs_pending) {
            g_fs_pending = 0;
            PostMessageW(h, WM_APP_FULLSCREEN, 0, 0);
        }
        return 0;
    }
    case WM_ENDSESSION:   // log-off or shutdown: Windows ends the process once this returns, past plat_exit
        if (w) plat_exit_hook_run();
        return 0;
    case WM_CLOSE:
        gfx_window_closed();
    case WM_ERASEBKGND:
        return 1;
    }
    return DefWindowProcW(h, m, w, l);
}

static void window_main(void *arg) {
    (void)arg;
    // Sizes in physical pixels: without this, Windows display scaling (150 % on many 4K monitors) reports the monitor
    // as 2560x1440, so the window size list stops there, and stretches the swapchain to the screen.
    // Looked up: the headers declare it only for _WIN32_WINNT 0x0605 and up (Windows 10 1703).
    BOOL(WINAPI * set_dpi)(HANDLE) =
        (BOOL(WINAPI *)(HANDLE))(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
    if (set_dpi) set_dpi((HANDLE)-4);   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    HINSTANCE inst = GetModuleHandleW(NULL);
    // Icon resource 1 of xcx.rc (runtime/xcx.ico): the title bar, the taskbar button and Alt+Tab.
    WNDCLASSEXW wc = {.cbSize = sizeof wc, .lpfnWndProc = wnd_proc, .hInstance = inst,
                      .hIcon = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                          GetSystemMetrics(SM_CYICON), LR_SHARED),
                      .hIconSm = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                            GetSystemMetrics(SM_CYSMICON), LR_SHARED),
                      .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .lpszClassName = L"XCXRecompWindow"};
    RegisterClassExW(&wc);
    int cw, ch;
    cfg_window_size(&cw, &ch);
    RECT r = {0, 0, cw, ch};
    AdjustWindowRect(&r, WND_STYLE, FALSE);
    // The window opens on top and asks for the foreground. It used to open at the bottom of the Z order without
    // activation, so the game's own console (xcx.exe is a console program: started from Explorer, its log window comes
    // up in front) and every other window covered it, and players took it for minimized (issue #58). Windows grants the
    // foreground to a process the user just started; when it refuses, the taskbar button flashes until the player
    // brings the window up, and XCX_FULLSCREEN waits for that first activation. The mouse cursor is not captured by the
    // activation: input_win.c waits for a click in the window.
    // XCX_BACKGROUND_WINDOW=1 (test runs): the window stays behind the user's windows without focus, no flashing,
    // never fullscreen at start, and F11 keeps the window's place.
    int background = g_background = cfg_get("XCX_BACKGROUND_WINDOW") && atoi(cfg_get("XCX_BACKGROUND_WINDOW"));
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"XCX Recomp", WND_STYLE, CW_USEDEFAULT, CW_USEDEFAULT,
                             r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    if (!g_hwnd) {
        rt_log("gfx: CreateWindowEx failed (%lu)", GetLastError());
        g_wnd_failed = 1;
    } else {
        if (coop_couch_first()) SetPropW(g_hwnd, COUCH_PROP, (HANDLE)(ULONG_PTR)coop_couch_first());
        if (background) {
            SetWindowPos(g_hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else if (!coop_couch_takes_focus()) {   // the second player's half beside the first player's
            SetWindowPos(g_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            g_fs_pending = gfx_cfg_window_mode() != GFX_WINDOWED;   // before the first WM_ACTIVATEAPP below
            if (g_fs_pending) g_last_full = gfx_cfg_window_mode();
            // SetWindowPos, not ShowWindow: the first ShowWindow of a process may take the show command of its
            // STARTUPINFO instead, and a console program's is the console's (minimized for a shortcut set so).
            SetWindowPos(g_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            if (!SetForegroundWindow(g_hwnd) || GetForegroundWindow() != g_hwnd) {
                FLASHWINFO fw = {.cbSize = sizeof fw, .hwnd = g_hwnd, .dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG};
                FlashWindowEx(&fw);
            }
        }
        note_applied();
        if (coop_couch_half()) g_fs_pending = 0, set_split(g_hwnd), hold_display(0);
        refresh_rate_update(g_hwnd, 1);
        // the first game's window is in front while this one opens, and may be the only one allowed to change that
        if (coop_couch_guest() && coop_couch_takes_focus() && GetForegroundWindow() != g_hwnd) gfx_window_ask_focus();
    }
    plat_event_set(&g_wnd_ready);
    if (g_wnd_failed) return;
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return;
}

// ---- gfx_wsys.h
// Makes the window on its thread and waits until it is there.
int wsys_open(void) {
    g_wnd_failed = 0;
    plat_event_init(&g_wnd_ready, 1, 0);
    if (!plat_thread_spawn(window_main, NULL, "window", 0)) rt_fatal("gfx: cannot start the window thread");
    plat_event_wait(&g_wnd_ready);
    return !g_wnd_failed;
}

VkSurfaceKHR wsys_surface(VkInstance inst) {
    VkWin32SurfaceCreateInfoKHR si = {.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                                      .hinstance = GetModuleHandleW(NULL), .hwnd = g_hwnd};
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkResult r = vkCreateWin32SurfaceKHR(inst, &si, NULL, &surface);
    if (r != VK_SUCCESS) rt_log("gfx: vkCreateWin32SurfaceKHR failed (%d)", (int)r);
    return r == VK_SUCCESS ? surface : VK_NULL_HANDLE;
}

void wsys_client_size(int *w, int *h) {
    RECT rc = {0};
    GetClientRect(g_hwnd, &rc);
    *w = rc.right, *h = rc.bottom;
}

int wsys_minimized(void) { return IsIconic(g_hwnd) != 0; }

void wsys_resize(int cw, int ch) {
    RECT r = {0, 0, cw, ch};
    AdjustWindowRect(&r, WND_STYLE, FALSE);
    SetWindowPos(g_hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void wsys_probe_focus(int in) { SendMessageW(g_hwnd, WM_ACTIVATEAPP, in ? TRUE : FALSE, 0); }

void wsys_probe_escape(void) { SendMessageW(g_hwnd, WM_KEYDOWN, VK_ESCAPE, 0); }

// The window thread's own request (other programs may hold the display on too, so the system's state would not tell).
int wsys_probe_display_held(void) {
    EXECUTION_STATE s = (EXECUTION_STATE)SendMessageW(g_hwnd, WM_APP_PROBE_DISPLAY, 0, 0);
    return (s & (ES_CONTINUOUS | ES_DISPLAY_REQUIRED)) == (ES_CONTINUOUS | ES_DISPLAY_REQUIRED);
}

int wsys_probe_click(int where) {
    if (where == 0) SendMessageW(g_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    else SendMessageW(g_hwnd, WM_MOUSEACTIVATE, (WPARAM)g_hwnd, MAKELPARAM(where == 1 ? HTCLIENT : HTCAPTION, WM_LBUTTONDOWN));
    return 1;
}
