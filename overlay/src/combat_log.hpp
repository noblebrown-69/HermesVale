#pragma once
// Incremental, read-only tailer for WoW combat logs (Logs/WoWCombatLog*.txt).
//
// Follows the newest log in a folder, reads only bytes appended since the last
// poll, and handles truncation and rotation (a newer file appearing). Keeps a
// ring buffer of recent events plus the latest zone from ZONE_CHANGE lines.

#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace hv {

struct CombatEvent {
    std::string time;     // "21:14:05" (from the log timestamp)
    std::string event;    // e.g. SPELL_DAMAGE, UNIT_DIED, ZONE_CHANGE
    std::string source;   // source name, if present
    std::string dest;     // destination name, if present
    std::string raw;      // the original line (bounded)
};

// Decoded damage, health and identity of one line, with or without the
// advanced-logging block (classic and WoW Forever v22 layouts).
struct CombatDetail {
    long long epoch = 0;         // UTC seconds, 0 if unparsable
    std::string srcGuid, dstGuid, ownerGuid, infoGuid, spell;
    unsigned srcFlags = 0, dstFlags = 0;
    bool damage = false;
    long long amount = 0;
    bool crit = false;
    long long hp = 0, maxHp = 0; // health of infoGuid when logged
    int level = 0;
};
CombatDetail decodeCombatEvent(const CombatEvent& e);

// Splits one combat-log line into its fields. Returns false for blank lines.
bool parseCombatLogLine(const std::string& line, CombatEvent& out);

// Splits a combat-log payload on commas, honouring quoted strings.
std::vector<std::string> splitCombatFields(const std::string& payload);

class CombatLogTail {
public:
    explicit CombatLogTail(std::filesystem::path logsDir, std::size_t capacity = 200);

    // Picks up new files and reads newly appended lines. Returns lines added.
    std::size_t poll();

    // Receives every event read, including those the ring buffer drops.
    void setSink(std::function<void(const CombatEvent&)> sink) { sink_ = std::move(sink); }

    const std::deque<CombatEvent>& recent() const { return ring_; }
    const std::filesystem::path& currentFile() const { return file_; }
    const std::string& zone() const { return zone_; }
    bool hasFile() const { return !file_.empty(); }
    // True when a log exists and grew within the last few seconds.
    bool live() const { return live_; }
    std::uint64_t totalLines() const { return total_; }

private:
    void openNewest();
    std::size_t readAppended();

    std::filesystem::path logsDir_;
    std::filesystem::path file_;
    std::ifstream in_;
    std::uintmax_t offset_ = 0;
    std::string partial_;
    std::function<void(const CombatEvent&)> sink_;
    std::deque<CombatEvent> ring_;
    std::size_t capacity_;
    std::string zone_;
    bool live_ = false;
    std::uint64_t total_ = 0;
    long long lastGrowth_ = 0;   // steady-clock seconds
    int pollsSinceScan_ = 0;
};

}  // namespace hv
