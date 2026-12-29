#pragma once
// Global show/hide hotkey for the HUD, plus a --toggle channel so a desktop
// shortcut can do the same job where global hotkeys are unavailable (Wayland).
//
//   Windows: RegisterHotKey on a message-only window.
//   Linux:   XGrabKey through libX11, loaded at runtime (no link dependency).
//            Works on X11 sessions. Under Wayland an X11 grab only sees keys
//            while an XWayland window has focus, so it is reported as limited.
//
// Read-only toward the game: this listens for one key combination on the
// desktop. It never sends input to WoW and never reads the screen.

#include <atomic>
#include <string>

namespace hv {

inline constexpr const char* kDefaultHotkey = "Ctrl+Shift+H";

struct HotkeySpec {
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool super = false;
    char key = 0;              // uppercase letter or digit
    std::string display;       // canonical, e.g. "Ctrl+Shift+H"
};

// Parses "Ctrl+Shift+H" (case-insensitive, spaces allowed). The key must be a
// single letter or digit, and at least one modifier is required so the hotkey
// never swallows ordinary typing.
bool parseHotkey(const std::string& text, HotkeySpec& out, std::string& error);

enum class HotkeyBackend { None, X11, XWaylandLimited, Win32 };

struct HotkeyStatus {
    HotkeyBackend backend = HotkeyBackend::None;
    bool registered = false;
    std::string detail;        // human readable explanation
};

class HotkeyListener {
public:
    HotkeyListener() = default;
    ~HotkeyListener();
    HotkeyListener(const HotkeyListener&) = delete;
    HotkeyListener& operator=(const HotkeyListener&) = delete;

    // Starts listening. toggleRequests is incremented on every hotkey press.
    HotkeyStatus start(const HotkeySpec& spec, std::atomic<int>* toggleRequests);
    void stop();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

// Single-instance channel used by --toggle.
// Returns true if a running HUD/watcher was found and asked to toggle.
bool sendToggleToRunningInstance(std::string& detail);

// Creates the listener side. Returns false if another instance owns it.
class ToggleServer {
public:
    ToggleServer() = default;
    ~ToggleServer();
    bool start(std::atomic<int>* toggleRequests, std::string& detail);
    void stop();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

const char* hotkeyBackendName(HotkeyBackend b);

}  // namespace hv
