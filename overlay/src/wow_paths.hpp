#pragma once
// WoW Forever folder, combat-log, and addon-snapshot discovery.
// Read-only: only looks for files the game writes.

#include <filesystem>
#include <string>
#include <vector>

namespace hv {

struct Discovery {
    std::filesystem::path foreverDir;                  // the _forever_ folder, if found
    std::vector<std::filesystem::path> logs;           // combat logs, newest first
    std::vector<std::filesystem::path> snapshots;      // SavedVariables/HermesVale.lua, newest first
};

// Finds the _forever_ folder from an explicit root, HV_WOW_ROOT, the current
// directory, or the usual Wine / Proton locations, then lists its logs and
// addon snapshots.
Discovery discover(const std::string& explicitRoot);

bool isCombatLogName(const std::filesystem::path& p);

std::string envOrEmpty(const char* name);

}  // namespace hv
