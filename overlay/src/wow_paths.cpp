#include "wow_paths.hpp"

#include <algorithm>
#include <cstdlib>

namespace fs = std::filesystem;

namespace hv {

std::string envOrEmpty(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

// Candidate WoW install roots, most specific first.
static std::vector<fs::path> candidateRoots(const std::string& explicitRoot) {
    std::vector<fs::path> roots;
    if (!explicitRoot.empty()) roots.emplace_back(explicitRoot);
    if (auto env = envOrEmpty("HV_WOW_ROOT"); !env.empty()) roots.emplace_back(env);

    std::error_code ec;
    roots.push_back(fs::current_path(ec));

#ifdef _WIN32
    for (const char* var : {"ProgramFiles(x86)", "ProgramFiles"}) {
        if (auto pf = envOrEmpty(var); !pf.empty())
            roots.push_back(fs::path(pf) / "World of Warcraft");
    }
#else
    if (auto home = envOrEmpty("HOME"); !home.empty()) {
        const fs::path h(home);
        roots.push_back(h / ".wine/drive_c/Program Files (x86)/World of Warcraft");
        roots.push_back(h / "Games/world-of-warcraft/drive_c/Program Files (x86)/World of Warcraft");

        // Steam Play (Proton) prefixes, native and Flatpak installs.
        const fs::path wow = fs::path("pfx/drive_c/Program Files (x86)/World of Warcraft");
        for (const fs::path& steam : {h / ".steam/steam", h / ".local/share/Steam",
                                      h / ".var/app/com.valvesoftware.Steam/.local/share/Steam"}) {
            std::error_code sec;
            const fs::path compat = steam / "steamapps/compatdata";
            if (!fs::is_directory(compat, sec)) continue;
            for (const auto& app : fs::directory_iterator(compat, sec)) {
                if (fs::is_directory(app.path() / wow / "_forever_", sec))
                    roots.push_back(app.path() / wow);
            }
        }
    }
#endif
    return roots;
}

bool isCombatLogName(const fs::path& p) {
    const std::string name = p.filename().string();
    return name.rfind("WoWCombatLog", 0) == 0 && p.extension() == ".txt";
}

// A root may be the WoW folder itself, the _forever_ folder, or a parent.
static std::vector<fs::path> foreverCandidates(const fs::path& root) {
    return {root / "_forever_", root, root / "World of Warcraft" / "_forever_"};
}

static void newestFirst(std::vector<fs::path>& v) {
    std::sort(v.begin(), v.end(), [](const fs::path& a, const fs::path& b) {
        std::error_code e1, e2;
        const auto ta = fs::last_write_time(a, e1);
        const auto tb = fs::last_write_time(b, e2);
        if (ta != tb) return ta > tb;
        return a.filename().string() > b.filename().string();
    });
}

Discovery discover(const std::string& explicitRoot) {
    Discovery d;
    std::error_code ec;
    for (const auto& root : candidateRoots(explicitRoot)) {
        for (const auto& cand : foreverCandidates(root)) {
            if (fs::is_directory(cand / "Interface", ec) ||
                fs::is_directory(cand / "Logs", ec) ||
                fs::is_directory(cand / "WTF", ec)) {
                d.foreverDir = cand;
                break;
            }
        }
        if (!d.foreverDir.empty()) break;
    }
    if (d.foreverDir.empty()) return d;

    const fs::path logs = d.foreverDir / "Logs";
    if (fs::is_directory(logs, ec)) {
        for (const auto& e : fs::directory_iterator(logs, ec)) {
            if (e.is_regular_file(ec) && isCombatLogName(e.path())) d.logs.push_back(e.path());
        }
        newestFirst(d.logs);
    }

    const fs::path accounts = d.foreverDir / "WTF" / "Account";
    if (fs::is_directory(accounts, ec)) {
        for (const auto& acct : fs::directory_iterator(accounts, ec)) {
            const fs::path sv = acct.path() / "SavedVariables" / "HermesVale.lua";
            if (fs::is_regular_file(sv, ec)) d.snapshots.push_back(sv);
        }
    }
    newestFirst(d.snapshots);
    return d;
}

}  // namespace hv
