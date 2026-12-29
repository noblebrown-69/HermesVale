#include "dock.hpp"

#include <SDL.h>
#include <SDL_syswm.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace hv {

namespace {

std::string lowerCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool parseIntStrict(const std::string& s, int& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    out = static_cast<int>(v);
    return true;
}

}  // namespace

bool parseNormalizedRect(const std::string& spec, NormalizedRect& out) {
    out = {};
    int vals[4] = {};
    std::size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        const auto comma = spec.find(',', pos);
        if (i < 3 && comma == std::string::npos) return false;
        if (i == 3 && comma != std::string::npos) return false;
        const std::string part = (comma == std::string::npos) ? spec.substr(pos) : spec.substr(pos, comma - pos);
        if (!parseIntStrict(part, vals[i])) return false;
        if (vals[i] < 0 || vals[i] > 10000) return false;
        pos = (comma == std::string::npos) ? spec.size() : comma + 1;
    }
    if (vals[2] <= 0 || vals[3] <= 0) return false;
    out.valid = true;
    out.x = static_cast<float>(vals[0]) / 10000.0f;
    out.y = static_cast<float>(vals[1]) / 10000.0f;
    out.w = static_cast<float>(vals[2]) / 10000.0f;
    out.h = static_cast<float>(vals[3]) / 10000.0f;
    return true;
}

ScreenRect computeDockedRect(const ScreenRect& wowClient,
                             const NormalizedRect& panelRect,
                             int nudgeX, int nudgeY,
                             int minW, int minH) {
    ScreenRect r;
    if (!wowClient.valid() || !panelRect.valid) return r;
    r.x = wowClient.x + static_cast<int>(std::lround(panelRect.x * static_cast<float>(wowClient.w))) + nudgeX;
    r.y = wowClient.y + static_cast<int>(std::lround(panelRect.y * static_cast<float>(wowClient.h))) + nudgeY;
    int w = static_cast<int>(std::lround(panelRect.w * static_cast<float>(wowClient.w)));
    int h = static_cast<int>(std::lround(panelRect.h * static_cast<float>(wowClient.h)));
    if (wowClient.w >= minW) w = std::clamp(w, minW, wowClient.w);
    else w = std::max(1, std::min(w, wowClient.w));
    if (wowClient.h >= minH) h = std::clamp(h, minH, wowClient.h);
    else h = std::max(1, std::min(h, wowClient.h));
    r.w = w;
    r.h = h;
    return r;
}

bool isWowWindowMatch(const std::string& title, const std::string& wmClass) {
    const std::string t = lowerCopy(title);
    const std::string c = lowerCopy(wmClass);
    if (t.find("blackgrok") != std::string::npos || t.find("hermesvale") != std::string::npos ||
        t.find("wowup") != std::string::npos || c.find("wowup") != std::string::npos) {
        return false;
    }
    if (t.find("world of warcraft") != std::string::npos) return true;
    if (c.find("wow.exe") != std::string::npos || c.find("wowclassic.exe") != std::string::npos ||
        c.find("wow_classic.exe") != std::string::npos || c.find("world of warcraft") != std::string::npos) {
        return true;
    }
    return false;
}

unsigned long nativeWindowId(SDL_Window* win) {
    if (!win) return 0;
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info)) return 0;
#ifdef _WIN32
    if (info.subsystem == SDL_SYSWM_WINDOWS) {
        return static_cast<unsigned long>(reinterpret_cast<std::uintptr_t>(info.info.win.window));
    }
#elif defined(__linux__)
    if (info.subsystem == SDL_SYSWM_X11) {
        return static_cast<unsigned long>(info.info.x11.window);
    }
#endif
    return 0;
}

#ifdef _WIN32

namespace {

struct EnumCtx {
    unsigned long ignore1 = 0;
    unsigned long ignore2 = 0;
    WowWindowInfo result;
};

BOOL CALLBACK enumWowProc(HWND hwnd, LPARAM lparam) {
    auto* ctx = reinterpret_cast<EnumCtx*>(lparam);
    const auto id = static_cast<unsigned long>(reinterpret_cast<std::uintptr_t>(hwnd));
    if (id == ctx->ignore1 || id == ctx->ignore2) return TRUE;
    wchar_t wtitle[256] = {};
    const int n = GetWindowTextW(hwnd, wtitle, 255);
    if (n <= 0) return TRUE;
    char utf8[512] = {};
    WideCharToMultiByte(CP_UTF8, 0, wtitle, n, utf8, sizeof(utf8) - 1, nullptr, nullptr);
    const std::string title(utf8);
    if (!isWowWindowMatch(title, "")) return TRUE;

    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    POINT pt{0, 0};
    ClientToScreen(hwnd, &pt);

    ctx->result.found = true;
    ctx->result.title = title;
    ctx->result.visible = IsWindowVisible(hwnd) && !IsIconic(hwnd) && (rc.right - rc.left) > 50 && (rc.bottom - rc.top) > 50;
    ctx->result.focused = ctx->result.visible && (GetForegroundWindow() == hwnd);
    ctx->result.client = {pt.x, pt.y, rc.right - rc.left, rc.bottom - rc.top};
    return FALSE;
}

}  // namespace

WowWindowInfo queryWowWindow(unsigned long ignoreWindowId, unsigned long ignoreWindowId2) {
    EnumCtx ctx{ignoreWindowId, ignoreWindowId2, {}};
    EnumWindows(&enumWowProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.result;
}

bool makeWindowClickThrough(SDL_Window* win) {
    if (!win) return false;
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_WINDOWS) return false;
    HWND hwnd = info.info.win.window;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    ex |= WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return true;
}

void restoreX11FocusIfNone(SDL_Window*) {}

#else  // Linux / X11

namespace {

using XDisplay = void;
using XWindow = unsigned long;
using XAtom = unsigned long;
using XserverRegion = unsigned long;

struct XWindowAttributesMin {
    int x, y;
    int width, height;
    int border_width;
    int depth;
    void* visual;
    XWindow root;
    int c_class;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    unsigned long colormap;
    int map_installed;
    int map_state;
    long all_event_masks;
    long your_event_mask;
    long do_not_propagate_mask;
    int override_redirect;
    void* screen;
};

struct XWMHintsMin {
    long flags;
    int input;
    int initial_state;
    unsigned long icon_pixmap;
    XWindow icon_window;
    int icon_x, icon_y;
    unsigned long icon_mask;
    unsigned long window_group;
};

struct DockXApi {
    void* x11 = nullptr;
    void* xfixes = nullptr;
    XDisplay* (*OpenDisplay)(const char*) = nullptr;
    int (*CloseDisplay)(XDisplay*) = nullptr;
    XWindow (*pDefaultRootWindow)(XDisplay*) = nullptr;
    XAtom (*InternAtom)(XDisplay*, const char*, int) = nullptr;
    int (*GetWindowProperty)(XDisplay*, XWindow, XAtom, long, long, int, XAtom,
                             XAtom*, int*, unsigned long*, unsigned long*, unsigned char**) = nullptr;
    int (*ChangeProperty)(XDisplay*, XWindow, XAtom, XAtom, int, int, const unsigned char*, int) = nullptr;
    int (*Free)(void*) = nullptr;
    int (*QueryTree)(XDisplay*, XWindow, XWindow*, XWindow*, XWindow**, unsigned int*) = nullptr;
    int (*GetWindowAttributes)(XDisplay*, XWindow, XWindowAttributesMin*) = nullptr;
    int (*GetGeometry)(XDisplay*, XWindow, XWindow*, int*, int*, unsigned int*, unsigned int*, unsigned int*, unsigned int*) = nullptr;
    int (*TranslateCoordinates)(XDisplay*, XWindow, XWindow, int, int, int*, int*, XWindow*) = nullptr;
    int (*GetInputFocus)(XDisplay*, XWindow*, int*) = nullptr;
    int (*SetInputFocus)(XDisplay*, XWindow, int, unsigned long) = nullptr;
    int (*SetWMHints)(XDisplay*, XWindow, XWMHintsMin*) = nullptr;
    int (*Sync)(XDisplay*, int) = nullptr;
    int (*Flush)(XDisplay*) = nullptr;
    int (*(*SetErrorHandler)(int (*)(XDisplay*, void*)))(XDisplay*, void*) = nullptr;

    XserverRegion (*FixesCreateRegion)(XDisplay*, void*, int) = nullptr;
    void (*FixesSetWindowShapeRegion)(XDisplay*, XWindow, int, int, int, XserverRegion) = nullptr;
    void (*FixesDestroyRegion)(XDisplay*, XserverRegion) = nullptr;
};

template <typename T>
bool loadSym(void* lib, const char* name, T& out) {
    out = reinterpret_cast<T>(dlsym(lib, name));
    return out != nullptr;
}

const DockXApi& getXApi() {
    static DockXApi api = [] {
        DockXApi a;
        a.x11 = dlopen("libX11.so.6", RTLD_LAZY);
        if (a.x11) {
            loadSym(a.x11, "XOpenDisplay", a.OpenDisplay);
            loadSym(a.x11, "XCloseDisplay", a.CloseDisplay);
            loadSym(a.x11, "XDefaultRootWindow", a.pDefaultRootWindow);
            loadSym(a.x11, "XInternAtom", a.InternAtom);
            loadSym(a.x11, "XGetWindowProperty", a.GetWindowProperty);
            loadSym(a.x11, "XChangeProperty", a.ChangeProperty);
            loadSym(a.x11, "XFree", a.Free);
            loadSym(a.x11, "XQueryTree", a.QueryTree);
            loadSym(a.x11, "XGetWindowAttributes", a.GetWindowAttributes);
            loadSym(a.x11, "XGetGeometry", a.GetGeometry);
            loadSym(a.x11, "XTranslateCoordinates", a.TranslateCoordinates);
            loadSym(a.x11, "XGetInputFocus", a.GetInputFocus);
            loadSym(a.x11, "XSetInputFocus", a.SetInputFocus);
            loadSym(a.x11, "XSetWMHints", a.SetWMHints);
            loadSym(a.x11, "XSync", a.Sync);
            loadSym(a.x11, "XFlush", a.Flush);
            loadSym(a.x11, "XSetErrorHandler", a.SetErrorHandler);
        }
        a.xfixes = dlopen("libXfixes.so.3", RTLD_LAZY);
        if (a.xfixes) {
            loadSym(a.xfixes, "XFixesCreateRegion", a.FixesCreateRegion);
            loadSym(a.xfixes, "XFixesSetWindowShapeRegion", a.FixesSetWindowShapeRegion);
            loadSym(a.xfixes, "XFixesDestroyRegion", a.FixesDestroyRegion);
        }
        return a;
    }();
    return api;
}

int ignoreXError(XDisplay*, void*) { return 0; }

std::string readStringProp(const DockXApi& x, XDisplay* dpy, XWindow win, XAtom prop) {
    if (!prop) return {};
    XAtom actualType = 0;
    int actualFormat = 0;
    unsigned long nitems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    if (x.GetWindowProperty(dpy, win, prop, 0, 128, 0, 0 /*AnyPropertyType*/,
                            &actualType, &actualFormat, &nitems, &bytesAfter, &data) != 0 || !data) {
        return {};
    }
    std::string out;
    if (actualFormat == 8 && nitems > 0) {
        out.assign(reinterpret_cast<const char*>(data), nitems);
        // WM_CLASS has embedded NULs between instance and class; replace with spaces.
        for (char& ch : out) if (ch == '\0') ch = ' ';
    }
    x.Free(data);
    return out;
}

bool hasAtomInProp(const DockXApi& x, XDisplay* dpy, XWindow win, XAtom prop, XAtom wanted) {
    if (!prop || !wanted) return false;
    XAtom actualType = 0;
    int actualFormat = 0;
    unsigned long nitems = 0, bytesAfter = 0;
    unsigned char* data = nullptr;
    if (x.GetWindowProperty(dpy, win, prop, 0, 64, 0, 4 /*XA_ATOM*/,
                            &actualType, &actualFormat, &nitems, &bytesAfter, &data) != 0 || !data) {
        return false;
    }
    bool found = false;
    if (actualFormat == 32) {
        const auto* atoms = reinterpret_cast<const unsigned long*>(data);
        for (unsigned long i = 0; i < nitems; ++i) {
            if (atoms[i] == wanted) { found = true; break; }
        }
    }
    x.Free(data);
    return found;
}

bool isAncestorOrSame(const DockXApi& x, XDisplay* dpy, XWindow ancestor, XWindow child) {
    if (!ancestor || !child) return false;
    if (ancestor == child) return true;
    XWindow cur = child;
    for (int depth = 0; depth < 16; ++depth) {
        XWindow root = 0, parent = 0;
        XWindow* children = nullptr;
        unsigned int nchildren = 0;
        if (!x.QueryTree(dpy, cur, &root, &parent, &children, &nchildren)) break;
        if (children) x.Free(children);
        if (parent == ancestor) return true;
        if (parent == 0 || parent == root || parent == cur) break;
        cur = parent;
    }
    return false;
}

void collectTreeWindows(const DockXApi& x, XDisplay* dpy, XWindow win, int depth, std::vector<XWindow>& out) {
    if (depth > 4) return;
    XWindow root = 0, parent = 0;
    XWindow* children = nullptr;
    unsigned int nchildren = 0;
    if (!x.QueryTree(dpy, win, &root, &parent, &children, &nchildren) || !children) return;
    for (unsigned int i = 0; i < nchildren; ++i) {
        out.push_back(children[i]);
        if (depth < 2) collectTreeWindows(x, dpy, children[i], depth + 1, out);
    }
    x.Free(children);
}

}  // namespace

WowWindowInfo queryWowWindow(unsigned long ignoreWindowId, unsigned long ignoreWindowId2) {
    WowWindowInfo info;
    const DockXApi& x = getXApi();
    if (!x.OpenDisplay || !x.CloseDisplay || !x.pDefaultRootWindow || !x.GetWindowProperty ||
        !x.GetWindowAttributes || !x.GetGeometry || !x.TranslateCoordinates || !x.QueryTree) {
        return info;
    }
    XDisplay* dpy = x.OpenDisplay(nullptr);
    if (!dpy) return info;

    auto* prevErr = x.SetErrorHandler ? x.SetErrorHandler(&ignoreXError) : nullptr;
    const XWindow root = x.pDefaultRootWindow(dpy);
    const XAtom aClientList = x.InternAtom(dpy, "_NET_CLIENT_LIST", 0);
    const XAtom aActiveWin = x.InternAtom(dpy, "_NET_ACTIVE_WINDOW", 0);
    const XAtom aNetName = x.InternAtom(dpy, "_NET_WM_NAME", 0);
    const XAtom aWmName = x.InternAtom(dpy, "WM_NAME", 0);
    const XAtom aWmClass = x.InternAtom(dpy, "WM_CLASS", 0);
    const XAtom aNetState = x.InternAtom(dpy, "_NET_WM_STATE", 0);
    const XAtom aHidden = x.InternAtom(dpy, "_NET_WM_STATE_HIDDEN", 0);

    std::vector<XWindow> candidates;
    {
        XAtom actualType = 0;
        int actualFormat = 0;
        unsigned long nitems = 0, bytesAfter = 0;
        unsigned char* data = nullptr;
        if (x.GetWindowProperty(dpy, root, aClientList, 0, 1024, 0, 33 /*XA_WINDOW*/,
                                &actualType, &actualFormat, &nitems, &bytesAfter, &data) == 0 && data) {
            if (actualFormat == 32) {
                const auto* wins = reinterpret_cast<const XWindow*>(data);
                candidates.assign(wins, wins + nitems);
            }
            x.Free(data);
        }
    }
    if (candidates.empty()) {
        collectTreeWindows(x, dpy, root, 0, candidates);
    }

    // Active window from EWMH, plus raw XGetInputFocus fallback.
    XWindow activeWin = 0;
    {
        XAtom actualType = 0;
        int actualFormat = 0;
        unsigned long nitems = 0, bytesAfter = 0;
        unsigned char* data = nullptr;
        if (x.GetWindowProperty(dpy, root, aActiveWin, 0, 1, 0, 33 /*XA_WINDOW*/,
                                &actualType, &actualFormat, &nitems, &bytesAfter, &data) == 0 && data) {
            if (actualFormat == 32 && nitems >= 1) activeWin = *reinterpret_cast<const XWindow*>(data);
            x.Free(data);
        }
    }
    XWindow focusWin = 0;
    int revert = 0;
    if (x.GetInputFocus) x.GetInputFocus(dpy, &focusWin, &revert);

    for (XWindow w : candidates) {
        if (w == 0 || w == ignoreWindowId || w == ignoreWindowId2) continue;
        std::string title = readStringProp(x, dpy, w, aNetName);
        if (title.empty()) title = readStringProp(x, dpy, w, aWmName);
        const std::string wmClass = readStringProp(x, dpy, w, aWmClass);
        if (!isWowWindowMatch(title, wmClass)) continue;

        XWindowAttributesMin attr{};
        if (!x.GetWindowAttributes(dpy, w, &attr)) continue;
        XWindow geomRoot = 0;
        int gx = 0, gy = 0;
        unsigned int gw = 0, gh = 0, border = 0, depth = 0;
        if (!x.GetGeometry(dpy, w, &geomRoot, &gx, &gy, &gw, &gh, &border, &depth)) continue;
        if (gw < 100 || gh < 100) continue;

        int sx = 0, sy = 0;
        XWindow child = 0;
        if (!x.TranslateCoordinates(dpy, w, root, 0, 0, &sx, &sy, &child)) continue;

        const bool isViewable = (attr.map_state == 2 /*IsViewable*/);
        const bool isHidden = hasAtomInProp(x, dpy, w, aNetState, aHidden);
        const bool vis = isViewable && !isHidden;
        const bool foc = vis && ((activeWin != 0 && (activeWin == w || isAncestorOrSame(x, dpy, w, activeWin))) ||
                                 (focusWin > 1 && isAncestorOrSame(x, dpy, w, focusWin)));

        info.found = true;
        info.title = title;
        info.visible = vis;
        info.focused = foc;
        info.client = {sx, sy, static_cast<int>(gw), static_cast<int>(gh)};
        if (vis) break;  // prefer a visible WoW window if multiple exist
    }

    if (x.SetErrorHandler && prevErr) x.SetErrorHandler(prevErr);
    x.CloseDisplay(dpy);
    return info;
}

bool makeWindowClickThrough(SDL_Window* win) {
    if (!win) return false;
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_X11) return false;

    const DockXApi& x = getXApi();
    if (!x.x11 || !x.InternAtom || !x.ChangeProperty || !x.Flush) return false;

    XDisplay* dpy = info.info.x11.display;
    const XWindow xwin = info.info.x11.window;
    auto* prevErr = x.SetErrorHandler ? x.SetErrorHandler(&ignoreXError) : nullptr;

    // 1. Empty XFixes ShapeInput region -> all mouse clicks/hovers pass through to WoW.
    bool shaped = false;
    if (x.FixesCreateRegion && x.FixesSetWindowShapeRegion && x.FixesDestroyRegion) {
        constexpr int kShapeInput = 2;
        XserverRegion empty = x.FixesCreateRegion(dpy, nullptr, 0);
        x.FixesSetWindowShapeRegion(dpy, xwin, kShapeInput, 0, 0, empty);
        x.FixesDestroyRegion(dpy, empty);
        shaped = true;
    }

    // 2. Non-focusable WM_HINTS (input = False) so showing never steals focus from WoW.
    if (x.SetWMHints) {
        XWMHintsMin hints{};
        hints.flags = 1L;  // InputHint
        hints.input = 0;   // False
        x.SetWMHints(dpy, xwin, &hints);
    }

    // 3. EWMH state: always-on-top, skip taskbar, skip pager.
    const XAtom aState = x.InternAtom(dpy, "_NET_WM_STATE", 0);
    const XAtom states[3] = {
        x.InternAtom(dpy, "_NET_WM_STATE_ABOVE", 0),
        x.InternAtom(dpy, "_NET_WM_STATE_SKIP_TASKBAR", 0),
        x.InternAtom(dpy, "_NET_WM_STATE_SKIP_PAGER", 0),
    };
    x.ChangeProperty(dpy, xwin, aState, 4 /*XA_ATOM*/, 32, 0 /*PropModeReplace*/,
                     reinterpret_cast<const unsigned char*>(states), 3);

    x.Flush(dpy);
    if (x.SetErrorHandler && prevErr) x.SetErrorHandler(prevErr);
    return shaped;
}

void restoreX11FocusIfNone(SDL_Window* win) {
    if (!win) return;
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_X11) return;

    const DockXApi& x = getXApi();
    if (!x.GetInputFocus || !x.SetInputFocus || !x.Sync) return;

    XDisplay* dpy = info.info.x11.display;
    const XWindow xwin = info.info.x11.window;
    auto* prevErr = x.SetErrorHandler ? x.SetErrorHandler(&ignoreXError) : nullptr;
    x.Sync(dpy, 0);
    XWindow focus = 0;
    int revert = 0;
    x.GetInputFocus(dpy, &focus, &revert);
    // When SDL_HideWindow unmaps a window focused with RevertToNone, X11 sets
    // input focus to None (0), which disables all passive XGrabKey grabs on the
    // root window. Restoring to PointerRoot keeps global hotkeys alive.
    if (focus == 0 || focus == xwin) {
        constexpr XWindow kPointerRoot = 1;
        constexpr int kRevertToPointerRoot = 1;
        x.SetInputFocus(dpy, kPointerRoot, kRevertToPointerRoot, 0 /*CurrentTime*/);
        x.Flush(dpy);
    }
    if (x.SetErrorHandler && prevErr) x.SetErrorHandler(prevErr);
}

#endif

}  // namespace hv

