#pragma once
// Docked answer box geometry, WoW window discovery, and click-through helpers.
//
// Maps a resolution-independent normalized rect from the in-game addon onto
// the WoW client window's real screen coordinates, and makes the docked answer
// window click-through and non-focus-stealing.
//
// Read-only toward the game: queries window geometry and focus only, never
// injects input into WoW and never reads pixels or memory.

#include <string>

struct SDL_Window;

namespace hv {

struct NormalizedRect {
    bool valid = false;
    float x = 0.0f;  // 0..1 from left of WoW client area
    float y = 0.0f;  // 0..1 from top of WoW client area
    float w = 0.0f;  // 0..1 width
    float h = 0.0f;  // 0..1 height
};

struct ScreenRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool valid() const { return w > 0 && h > 0; }
    bool operator==(const ScreenRect& o) const {
        return x == o.x && y == o.y && w == o.w && h == o.h;
    }
    bool operator!=(const ScreenRect& o) const { return !(*this == o); }
};

struct WowWindowInfo {
    bool found = false;
    bool visible = false;   // mapped and not minimized
    bool focused = false;   // active / has keyboard focus
    ScreenRect client;      // inner client area in screen coordinates
    std::string title;
};

// Parses "xxxx,yyyy,wwww,hhhh" where each value is 0..10000 (0.01% units).
bool parseNormalizedRect(const std::string& spec, NormalizedRect& out);

// Maps a normalized WoW UI rect onto the WoW client screen rect with pixel nudge.
ScreenRect computeDockedRect(const ScreenRect& wowClient,
                             const NormalizedRect& panelRect,
                             int nudgeX, int nudgeY,
                             int minW = 160, int minH = 80);

// Returns true if a window title/class belongs to World of Warcraft (native or Wine/Proton).
bool isWowWindowMatch(const std::string& title, const std::string& wmClass);

// Finds the WoW window and reports its client-area screen rect and focus state.
// ignoreWindowId skips our own HUD window(s) if provided.
WowWindowInfo queryWowWindow(unsigned long ignoreWindowId = 0, unsigned long ignoreWindowId2 = 0);

// Returns the platform window handle/ID for an SDL window (X11 Window on Linux, HWND cast on Win32).
unsigned long nativeWindowId(SDL_Window* win);

// Configures a docked SDL window to be click-through, always-on-top, non-activating,
// and hidden from the taskbar/pager. Safe to call after creation and after SDL_ShowWindow.
bool makeWindowClickThrough(SDL_Window* win);

// Linux/X11: after hiding a focused SDL window, if X11 focus reverted to None
// (which silences root-window XGrabKey hotkeys), restore focus to PointerRoot.
void restoreX11FocusIfNone(SDL_Window* win);

}  // namespace hv

