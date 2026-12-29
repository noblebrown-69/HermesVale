#include "hotkey.hpp"

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace hv {

namespace {

std::string trimCopy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string lowerCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

bool parseHotkey(const std::string& text, HotkeySpec& out, std::string& error) {
    HotkeySpec spec;
    std::stringstream ss(text);
    std::string part;
    bool haveKey = false;
    while (std::getline(ss, part, '+')) {
        const std::string p = lowerCopy(trimCopy(part));
        if (p.empty()) {
            error = "empty part in hotkey '" + text + "'";
            return false;
        }
        if (p == "ctrl" || p == "control") spec.ctrl = true;
        else if (p == "shift") spec.shift = true;
        else if (p == "alt") spec.alt = true;
        else if (p == "super" || p == "win" || p == "meta") spec.super = true;
        else if (p.size() == 1 && std::isalnum(static_cast<unsigned char>(p[0]))) {
            if (haveKey) {
                error = "hotkey '" + text + "' has more than one key";
                return false;
            }
            spec.key = static_cast<char>(std::toupper(static_cast<unsigned char>(p[0])));
            haveKey = true;
        } else {
            error = "unknown hotkey part '" + part + "'";
            return false;
        }
    }
    if (!haveKey) {
        error = "hotkey '" + text + "' has no letter or digit";
        return false;
    }
    if (!(spec.ctrl || spec.shift || spec.alt || spec.super)) {
        error = "hotkey '" + text + "' needs at least one modifier (Ctrl, Shift, Alt)";
        return false;
    }
    spec.display.clear();
    if (spec.ctrl) spec.display += "Ctrl+";
    if (spec.alt) spec.display += "Alt+";
    if (spec.shift) spec.display += "Shift+";
    if (spec.super) spec.display += "Super+";
    spec.display += spec.key;
    out = spec;
    return true;
}

const char* hotkeyBackendName(HotkeyBackend b) {
    switch (b) {
        case HotkeyBackend::X11: return "X11";
        case HotkeyBackend::XWaylandLimited: return "XWayland (limited)";
        case HotkeyBackend::Win32: return "Windows RegisterHotKey";
        default: return "none";
    }
}

// ============================================================ Windows =====
#ifdef _WIN32

struct HotkeyListener::Impl {
    std::thread thread;
    DWORD threadId = 0;
    std::atomic<bool> stop{false};
    std::atomic<int> result{0};   // 0 pending, 1 ok, -1 failed
};

HotkeyListener::~HotkeyListener() { stop(); }

HotkeyStatus HotkeyListener::start(const HotkeySpec& spec, std::atomic<int>* toggleRequests) {
    stop();
    HotkeyStatus st;
    st.backend = HotkeyBackend::Win32;
    impl_ = new Impl;
    Impl* im = impl_;
    im->thread = std::thread([im, spec, toggleRequests] {
        im->threadId = GetCurrentThreadId();
        UINT mods = MOD_NOREPEAT;
        if (spec.ctrl) mods |= MOD_CONTROL;
        if (spec.shift) mods |= MOD_SHIFT;
        if (spec.alt) mods |= MOD_ALT;
        if (spec.super) mods |= MOD_WIN;
        const BOOL ok = RegisterHotKey(nullptr, 1, mods, static_cast<UINT>(spec.key));
        im->result = ok ? 1 : -1;
        if (!ok) return;
        MSG msg;
        while (GetMessage(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_HOTKEY && toggleRequests) toggleRequests->fetch_add(1);
            if (msg.message == WM_QUIT) break;
        }
        UnregisterHotKey(nullptr, 1);
    });
    while (im->result == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    st.registered = im->result == 1;
    st.detail = st.registered ? spec.display + " registered with RegisterHotKey"
                              : spec.display + " could not be registered (already used by another app?)";
    if (!st.registered) stop();
    return st;
}

void HotkeyListener::stop() {
    if (!impl_) return;
    if (impl_->thread.joinable()) {
        if (impl_->threadId) PostThreadMessage(impl_->threadId, WM_QUIT, 0, 0);
        impl_->thread.join();
    }
    delete impl_;
    impl_ = nullptr;
}

namespace {
const wchar_t* kToggleEvent = L"Local\\HermesValeToggle";
const wchar_t* kInstanceMutex = L"Local\\HermesValeInstance";
}  // namespace

bool sendToggleToRunningInstance(std::string& detail) {
    HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, kToggleEvent);
    if (!h) {
        detail = "no running HermesVale HUD found";
        return false;
    }
    SetEvent(h);
    CloseHandle(h);
    detail = "toggle sent to the running HUD";
    return true;
}

struct ToggleServer::Impl {
    HANDLE event = nullptr;
    HANDLE mutex = nullptr;
    std::thread thread;
    std::atomic<bool> stop{false};
};

ToggleServer::~ToggleServer() { stop(); }

bool ToggleServer::start(std::atomic<int>* toggleRequests, std::string& detail) {
    stop();
    impl_ = new Impl;
    impl_->mutex = CreateMutexW(nullptr, TRUE, kInstanceMutex);
    if (impl_->mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        detail = "another HermesVale instance is already running";
        CloseHandle(impl_->mutex);
        impl_->mutex = nullptr;
        return false;
    }
    impl_->event = CreateEventW(nullptr, FALSE, FALSE, kToggleEvent);
    if (!impl_->event) {
        detail = "could not create the toggle event";
        return true;  // not fatal: the HUD still runs
    }
    Impl* im = impl_;
    im->thread = std::thread([im, toggleRequests] {
        while (!im->stop) {
            if (WaitForSingleObject(im->event, 250) == WAIT_OBJECT_0 && toggleRequests)
                toggleRequests->fetch_add(1);
        }
    });
    detail = "listening for --toggle";
    return true;
}

void ToggleServer::stop() {
    if (!impl_) return;
    impl_->stop = true;
    if (impl_->thread.joinable()) impl_->thread.join();
    if (impl_->event) CloseHandle(impl_->event);
    if (impl_->mutex) CloseHandle(impl_->mutex);
    delete impl_;
    impl_ = nullptr;
}

// ============================================================== Linux =====
#else

namespace {

// Minimal Xlib surface, resolved with dlopen so the binary still starts on a
// system without libX11 (it simply reports that no global hotkey is available).
using XDisplay = void;
struct XKeyEventMin {  // matches the layout prefix of XKeyEvent
    int type;
    unsigned long serial;
    int send_event;
    XDisplay* display;
    unsigned long window;
    unsigned long root;
    unsigned long subwindow;
    unsigned long time;
    int x, y, x_root, y_root;
    unsigned int state;
    unsigned int keycode;
};
union XEventMin {
    int type;
    XKeyEventMin xkey;
    long pad[24];
};

struct XApi {
    void* lib = nullptr;
    XDisplay* (*OpenDisplay)(const char*) = nullptr;
    int (*CloseDisplay)(XDisplay*) = nullptr;
    unsigned long (*DefaultRootWindow)(XDisplay*) = nullptr;
    int (*KeysymToKeycode)(XDisplay*, unsigned long) = nullptr;
    int (*GrabKey)(XDisplay*, int, unsigned int, unsigned long, int, int, int) = nullptr;
    int (*UngrabKey)(XDisplay*, int, unsigned int, unsigned long) = nullptr;
    int (*Pending)(XDisplay*) = nullptr;
    int (*NextEvent)(XDisplay*, XEventMin*) = nullptr;
    int (*Sync)(XDisplay*, int) = nullptr;
    int (*PeekEvent)(XDisplay*, XEventMin*) = nullptr;
    int (*ConnectionNumber)(XDisplay*) = nullptr;
    int (*QueryKeymap)(XDisplay*, char*) = nullptr;
    int (*(*SetErrorHandler)(int (*)(XDisplay*, void*)))(XDisplay*, void*) = nullptr;
};

template <typename T>
bool sym(void* lib, const char* name, T& out) {
    out = reinterpret_cast<T>(dlsym(lib, name));
    return out != nullptr;
}

bool loadX(XApi& x) {
    x.lib = dlopen("libX11.so.6", RTLD_LAZY);
    if (!x.lib) return false;
    return sym(x.lib, "XOpenDisplay", x.OpenDisplay) && sym(x.lib, "XCloseDisplay", x.CloseDisplay) &&
           sym(x.lib, "XDefaultRootWindow", x.DefaultRootWindow) &&
           sym(x.lib, "XKeysymToKeycode", x.KeysymToKeycode) && sym(x.lib, "XGrabKey", x.GrabKey) &&
           sym(x.lib, "XUngrabKey", x.UngrabKey) && sym(x.lib, "XPending", x.Pending) &&
           sym(x.lib, "XNextEvent", x.NextEvent) && sym(x.lib, "XSync", x.Sync) && sym(x.lib, "XPeekEvent", x.PeekEvent) &&
           sym(x.lib, "XConnectionNumber", x.ConnectionNumber) && sym(x.lib, "XQueryKeymap", x.QueryKeymap) &&
           sym(x.lib, "XSetErrorHandler", x.SetErrorHandler);
}

constexpr unsigned int kShiftMask = 1 << 0;
constexpr unsigned int kLockMask = 1 << 1;
constexpr unsigned int kControlMask = 1 << 2;
constexpr unsigned int kMod1Mask = 1 << 3;
constexpr unsigned int kMod2Mask = 1 << 4;
constexpr unsigned int kMod4Mask = 1 << 6;
constexpr int kGrabModeAsync = 1;
constexpr int kKeyPress = 2;
constexpr int kKeyRelease = 3;
constexpr int kMappingNotify = 34;

std::atomic<int> g_xErrors{0};
int countXError(XDisplay*, void*) {
    g_xErrors.fetch_add(1);
    return 0;
}

std::string socketPath() {
    const char* rt = std::getenv("XDG_RUNTIME_DIR");
    std::string dir = (rt && *rt) ? rt : "/tmp";
    return dir + "/hermesvale-toggle.sock";
}

}  // namespace

struct HotkeyListener::Impl {
    XApi x;
    XDisplay* dpy = nullptr;
    std::thread thread;
    std::atomic<bool> stop{false};
    int keycode = 0;
    unsigned long root = 0;
    unsigned int mods = 0;
    unsigned long keysym = 0;
};

HotkeyListener::~HotkeyListener() { stop(); }

HotkeyStatus HotkeyListener::start(const HotkeySpec& spec, std::atomic<int>* toggleRequests) {
    stop();
    HotkeyStatus st;
    const char* display = std::getenv("DISPLAY");
    if (!display || !*display) {
        st.detail = "no X display (DISPLAY unset); global hotkey unavailable. Use --toggle from a desktop shortcut.";
        return st;
    }
    impl_ = new Impl;
    if (!loadX(impl_->x)) {
        st.detail = "libX11 not available; global hotkey unavailable. Use --toggle from a desktop shortcut.";
        stop();
        return st;
    }
    XApi& x = impl_->x;
    impl_->dpy = x.OpenDisplay(nullptr);
    if (!impl_->dpy) {
        st.detail = "could not open the X display; global hotkey unavailable. Use --toggle.";
        stop();
        return st;
    }
    const char* session = std::getenv("XDG_SESSION_TYPE");
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const bool isWayland = (session && std::strcmp(session, "wayland") == 0) || (wayland && *wayland);
    st.backend = isWayland ? HotkeyBackend::XWaylandLimited : HotkeyBackend::X11;

    // Letters are Latin-1 keysyms; digits likewise.
    const unsigned long keysym = static_cast<unsigned char>(
        std::isalpha(static_cast<unsigned char>(spec.key)) ? std::tolower(static_cast<unsigned char>(spec.key)) : spec.key);
    impl_->keysym = keysym;
    impl_->keycode = x.KeysymToKeycode(impl_->dpy, keysym);
    impl_->root = x.DefaultRootWindow(impl_->dpy);
    if (!impl_->keycode) {
        st.detail = "key not present in the current keyboard layout";
        stop();
        return st;
    }
    unsigned int mods = 0;
    if (spec.shift) mods |= kShiftMask;
    if (spec.ctrl) mods |= kControlMask;
    if (spec.alt) mods |= kMod1Mask;
    if (spec.super) mods |= kMod4Mask;
    impl_->mods = mods;

    g_xErrors = 0;
    auto* prev = x.SetErrorHandler(&countXError);
    const unsigned int locks[] = {0, kLockMask, kMod2Mask, kLockMask | kMod2Mask};
    for (unsigned int l : locks)
        x.GrabKey(impl_->dpy, impl_->keycode, mods | l, impl_->root, 0, kGrabModeAsync, kGrabModeAsync);
    x.Sync(impl_->dpy, 0);
    x.SetErrorHandler(prev);
    if (g_xErrors > 0) {
        st.detail = spec.display + " is already grabbed by another program";
        stop();
        return st;
    }
    st.registered = true;
    st.detail = spec.display + (isWayland ? " grabbed through XWayland: works only while an XWayland window has focus. "
                                            "Bind a desktop shortcut to 'hermesvale --toggle' for a reliable toggle."
                                          : " grabbed with XGrabKey");

    Impl* im = impl_;
    im->thread = std::thread([im, toggleRequests] {
        const int fd = im->x.ConnectionNumber(im->dpy);
        auto lastPress = std::chrono::steady_clock::time_point{};
                while (!im->stop) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(fd, &fds);
            timeval tv{0, 100 * 1000};
            select(fd + 1, &fds, nullptr, nullptr, &tv);
            while (im->x.Pending(im->dpy) > 0) {
                XEventMin ev;
                im->x.NextEvent(im->dpy, &ev);
                if (ev.type == kMappingNotify) {
                    const unsigned int locks[] = {0, kLockMask, kMod2Mask, kLockMask | kMod2Mask};
                    for (unsigned int l : locks)
                        im->x.UngrabKey(im->dpy, im->keycode, im->mods | l, im->root);
                    const int nk = im->x.KeysymToKeycode(im->dpy, im->keysym);
                    if (nk) {
                        im->keycode = nk;
                        for (unsigned int l : locks)
                            im->x.GrabKey(im->dpy, im->keycode, im->mods | l, im->root, 0, kGrabModeAsync, kGrabModeAsync);
                        im->x.Sync(im->dpy, 0);
                    }
                    continue;
                }
                if (ev.type == kKeyRelease && im->x.Pending(im->dpy) > 0) {
                    XEventMin next{};
                    im->x.PeekEvent(im->dpy, &next);
                    if (next.type == kKeyPress && next.xkey.keycode == ev.xkey.keycode &&
                        next.xkey.time == ev.xkey.time) {
                        im->x.NextEvent(im->dpy, &next);
                        continue;
                    }
                }
                if (ev.type == kKeyPress && static_cast<int>(ev.xkey.keycode) == im->keycode && toggleRequests) {
                    const auto now = std::chrono::steady_clock::now();
                    if (lastPress.time_since_epoch().count() == 0 ||
                        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPress).count() >= 120) {
                        lastPress = now;
                        toggleRequests->fetch_add(1);
                    }
                }
            }
        }
    });
    return st;
}

void HotkeyListener::stop() {
    if (!impl_) return;
    impl_->stop = true;
    if (impl_->thread.joinable()) impl_->thread.join();
    if (impl_->dpy) {
        if (impl_->keycode) {
            const unsigned int locks[] = {0, kLockMask, kMod2Mask, kLockMask | kMod2Mask};
            for (unsigned int l : locks)
                impl_->x.UngrabKey(impl_->dpy, impl_->keycode, impl_->mods | l, impl_->root);
        }
        impl_->x.CloseDisplay(impl_->dpy);
    }
    if (impl_->x.lib) dlclose(impl_->x.lib);
    delete impl_;
    impl_ = nullptr;
}

bool sendToggleToRunningInstance(std::string& detail) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        detail = "socket failed";
        return false;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = socketPath();
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        detail = "no running HermesVale HUD found";
        return false;
    }
    const char msg[] = "toggle\n";
    const ssize_t n = write(fd, msg, sizeof(msg) - 1);
    close(fd);
    detail = n > 0 ? "toggle sent to the running HUD" : "toggle send failed";
    return n > 0;
}

struct ToggleServer::Impl {
    int fd = -1;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::string path;
};

ToggleServer::~ToggleServer() { stop(); }

bool ToggleServer::start(std::atomic<int>* toggleRequests, std::string& detail) {
    stop();
    impl_ = new Impl;
    impl_->path = socketPath();
    impl_->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (impl_->fd < 0) {
        detail = "toggle socket unavailable";
        return true;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, impl_->path.c_str(), sizeof(addr.sun_path) - 1);
    if (bind(impl_->fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        // Either a live instance owns the socket, or a crash left it stale.
        const int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const bool live = probe >= 0 && connect(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
        if (probe >= 0) close(probe);
        if (live) {
            close(impl_->fd);
            impl_->fd = -1;
            detail = "another HermesVale instance is already running";
            return false;
        }
        unlink(impl_->path.c_str());
        if (bind(impl_->fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            close(impl_->fd);
            impl_->fd = -1;
            detail = "toggle socket unavailable";
            return true;
        }
    }
    listen(impl_->fd, 4);
    Impl* im = impl_;
    im->thread = std::thread([im, toggleRequests] {
        while (!im->stop) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(im->fd, &fds);
            timeval tv{0, 150 * 1000};
            if (select(im->fd + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;
            const int c = accept(im->fd, nullptr, nullptr);
            if (c < 0) continue;
            char buf[32];
            const ssize_t n = read(c, buf, sizeof(buf));
            close(c);
            if (n > 0 && toggleRequests) toggleRequests->fetch_add(1);
        }
    });
    detail = "listening for --toggle on " + impl_->path;
    return true;
}

void ToggleServer::stop() {
    if (!impl_) return;
    impl_->stop = true;
    if (impl_->thread.joinable()) impl_->thread.join();
    if (impl_->fd >= 0) {
        close(impl_->fd);
        unlink(impl_->path.c_str());
    }
    delete impl_;
    impl_ = nullptr;
}

#endif

}  // namespace hv
