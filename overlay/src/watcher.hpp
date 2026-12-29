#pragma once
// Proactive Watch / Coach Mode: observes deltas in SavedVariables and the
// combat log, rate-limits alerts per event kind, and emits compact alert cards
// with one-click "Ask Bot" prompts.

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "bot_router.hpp"

namespace hv {

enum class WatchKind {
    ZoneChange,
    QuestAccepted,
    QuestCompleted,
    LevelUp,
    PlayerDeath,
    BossEncounter,
    DamageSpike,
    Danger,
};

struct WatchAlert {
    std::uint64_t id = 0;
    WatchKind kind = WatchKind::ZoneChange;
    std::string title;
    std::string detail;
    std::string askPrompt;
    std::string timeLabel;
};

class GameWatcher {
public:
    explicit GameWatcher(double cooldownSeconds = 30.0, int damageSpikeThreshold = 250);

    // Resets baseline state (no alerts emitted on the next first snapshot).
    void reset();

    // Compares ctx against the previous state and returns any newly triggered
    // alerts. nowSeconds is a monotonic timestamp (injectable for unit tests).
    std::vector<WatchAlert> update(const GameContext& ctx, std::uint64_t totalLogLines, double nowSeconds);

private:
    bool canEmit(WatchKind kind, double nowSeconds);
    WatchAlert makeAlert(WatchKind kind, std::string title, std::string detail,
                         std::string askPrompt, std::string timeLabel);

    double cooldown_;
    int spikeThreshold_;
    bool initializedSnapshot_ = false;
    bool initializedLog_ = false;

    std::string lastZone_;
    int lastLevel_ = 0;
    std::string playerName_;
    std::unordered_map<std::string, bool> lastQuests_;  // quest key -> complete

    std::uint64_t lastTotalLogLines_ = 0;
    std::unordered_map<int, double> lastEmit_;          // WatchKind -> nowSeconds
    std::uint64_t nextId_ = 1;
};

const char* watchKindLabel(WatchKind kind);

}  // namespace hv
