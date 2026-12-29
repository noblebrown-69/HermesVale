#pragma once
// Detects whether the WoW client process is running by looking at the process
// list only (names). No memory reading, no handles into the game.

#include <string_view>

namespace hv {

// True for Wow.exe and the other WoW client executable names (case-insensitive,
// with or without a path). WowUp and launchers do not match.
bool isWowExecutableName(std::string_view name);

// Scans /proc on Linux (comm and argv[0], which covers Proton/Wine) or the
// process snapshot on Windows.
bool wowIsRunning();

}  // namespace hv
