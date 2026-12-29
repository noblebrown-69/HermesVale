#pragma once
// Reader for the companion addon's SavedVariables file:
//   WTF/Account/<account>/SavedVariables/HermesVale.lua
//
// Parses the subset of Lua that the game writes (tables, strings, numbers,
// booleans, nil) with a small bounded recursive-descent parser. No Lua
// interpreter is embedded, and nothing is ever written back.

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace hv {

struct Objective {
    std::string text;            // as the client shows it, e.g. "Defias Trapper slain: 5/15"
    std::string type;            // monster, item, object, event
    int have = 0;
    int need = 0;
    bool done = false;
};

struct Quest {
    std::string title;
    long long questID = 0;
    int level = 0;
    bool complete = false;
    std::vector<Objective> objectives{};
    std::string turnIn{};        // the client's own completion text
    bool partial = false;        // a live frame carried only the first objective
};

struct XpRow { long long xp = 0, secs = 0; };

struct Snapshot {
    bool valid = false;          // a HermesValeDB table was found
    std::string addonVersion;
    std::string reason;          // what triggered the snapshot (login, logout, ...)
    long long updated = 0;       // game time() of the snapshot

    std::string name;
    std::string realm;
    std::string klass;           // localized class name
    std::string classFile;
    std::string faction;
    std::string race;              // localized race name
    std::string raceFile;
    std::string sex;               // "male", "female", or empty
    int level = 0;

    std::string zone;
    std::string subzone;
    std::string mapName;
    long long mapID = 0;
    bool hasCoords = false;
    double x = 0.0;
    double y = 0.0;

    std::vector<Quest> quests;

    bool hasBags = false;
    int bagSlots = 0;
    int bagUsed = 0;
    long long money = 0;         // copper
    int gearCount = 0;
    long long xp = 0, xpMax = 0;
    std::map<std::string, XpRow> xpLedger;   // cumulative per zone
};

struct SnapshotResult {
    bool ok = false;
    Snapshot snapshot;
    std::string error;
};

// Parses SavedVariables text. Never throws; on malformed input it returns
// whatever was read before the error, with ok = false.
SnapshotResult parseSavedVariables(const std::string& text);

// Reads and parses a file (bounded to a few MiB).
SnapshotResult loadSavedVariables(const std::filesystem::path& file);

// One entry from the companion addon's QuestData.lua (parsed, never executed).
struct QuestEntry {
    std::string quest, npc, role, zone, note, source;
    std::vector<std::string> keywords;
    bool hasCoords = false;
    double x = 0.0;
    double y = 0.0;
};

bool parseQuestData(const std::string& text, std::vector<QuestEntry>& out);

// "12g 34s 56c"
std::string formatMoney(long long copper);

}  // namespace hv
