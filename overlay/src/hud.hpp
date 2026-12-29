#pragma once
// The HUD: a borderless, always-on-top, semi-transparent Dear ImGui window.

#include <filesystem>
#include <string>

namespace hv {

struct HudOptions {
    std::string wowRoot;       // explicit WoW root (may be empty)
    std::string configPath;    // explicit config file (may be empty)
    std::filesystem::path exeDir;
    bool demoState = false;    // show built-in sample context and a sample Q&A
    double exitAfterSeconds = 0.0;  // 0 = run until closed
    int windowX = -1;          // -1 = centered
    int windowY = -1;
    bool watchWow = false;     // --watch-wow: start hidden, follow the WoW process
    std::string hotkey;        // --hotkey override (empty = config or default)
};

// Runs the HUD until the user closes it. Returns a process exit code.
int runHud(const HudOptions& opts);

}  // namespace hv
