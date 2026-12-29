#include "watcher.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace hv {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string questKey(const Quest& q) {
    if (q.questID > 0) return "#" + std::to_string(q.questID);
    return lower(q.title);
}

}  // namespace

const char* watchKindLabel(WatchKind kind) {
    switch (kind) {
        case WatchKind::ZoneChange: return "Zone";
        case WatchKind::QuestAccepted: return "Quest";
        case WatchKind::QuestCompleted: return "Complete";
        case WatchKind::LevelUp: return "Level Up";
        case WatchKind::PlayerDeath: return "Death";
        case WatchKind::BossEncounter: return "Boss";
        case WatchKind::Danger: return "Danger";
        case WatchKind::DamageSpike: return "Spike";
    }
    return "Watch";
}

GameWatcher::GameWatcher(double cooldownSeconds, int damageSpikeThreshold)
    : cooldown_(cooldownSeconds), spikeThreshold_(damageSpikeThreshold) {}

void GameWatcher::reset() {
    initializedSnapshot_ = false;
    initializedLog_ = false;
    lastZone_.clear();
    lastLevel_ = 0;
    playerName_.clear();
    lastQuests_.clear();
    lastTotalLogLines_ = 0;
    lastEmit_.clear();
}

bool GameWatcher::canEmit(WatchKind kind, double nowSeconds) {
    const int k = static_cast<int>(kind);
    auto it = lastEmit_.find(k);
    if (it != lastEmit_.end() && (nowSeconds - it->second) < cooldown_) return false;
    lastEmit_[k] = nowSeconds;
    return true;
}

WatchAlert GameWatcher::makeAlert(WatchKind kind, std::string title, std::string detail,
                                  std::string askPrompt, std::string timeLabel) {
    WatchAlert a;
    a.id = nextId_++;
    a.kind = kind;
    a.title = std::move(title);
    a.detail = std::move(detail);
    a.askPrompt = std::move(askPrompt);
    a.timeLabel = std::move(timeLabel);
    return a;
}

std::vector<WatchAlert> GameWatcher::update(const GameContext& ctx, std::uint64_t totalLogLines,
                                            double nowSeconds) {
    std::vector<WatchAlert> alerts;

    if (ctx.hasSnapshot && ctx.snapshot.valid) {
        const Snapshot& s = ctx.snapshot;
        if (!s.name.empty()) playerName_ = s.name;

        if (!initializedSnapshot_) {
            initializedSnapshot_ = true;
            lastZone_ = s.zone;
            lastLevel_ = s.level;
            lastQuests_.clear();
            for (const auto& q : s.quests) lastQuests_[questKey(q)] = q.complete;
        } else {
            if (s.level > lastLevel_ && lastLevel_ > 0) {
                if (canEmit(WatchKind::LevelUp, nowSeconds)) {
                    alerts.push_back(makeAlert(
                        WatchKind::LevelUp,
                        "Level " + std::to_string(s.level) + "!",
                        s.name + " reached level " + std::to_string(s.level) + " " + s.klass + ".",
                        "I just hit level " + std::to_string(s.level) + " as a " + s.klass +
                            ". What new spells, talents, or upgrades should I pick up?",
                        "now"));
                }
            }
            lastLevel_ = s.level;

            if (!s.zone.empty() && s.zone != lastZone_) {
                if (!lastZone_.empty() && canEmit(WatchKind::ZoneChange, nowSeconds)) {
                    alerts.push_back(makeAlert(
                        WatchKind::ZoneChange,
                        "Entered " + s.zone,
                        s.subzone.empty() || s.subzone == s.zone ? ("Moved from " + lastZone_) : s.subzone,
                        "I just entered " + s.zone +
                            ". Any quick tips, nearby quests, or hazards to watch for at level " +
                            std::to_string(s.level) + "?",
                        "now"));
                }
                lastZone_ = s.zone;
            }

            std::unordered_map<std::string, bool> curQuests;
            for (const auto& q : s.quests) {
                const std::string key = questKey(q);
                curQuests[key] = q.complete;
                auto prev = lastQuests_.find(key);
                if (prev == lastQuests_.end()) {
                    if (canEmit(WatchKind::QuestAccepted, nowSeconds)) {
                        alerts.push_back(makeAlert(
                            WatchKind::QuestAccepted,
                            "Quest accepted: " + q.title,
                            q.level > 0 ? ("Level " + std::to_string(q.level) + " quest") : "New active quest",
                            "I just accepted the quest \"" + q.title +
                                "\". Where should I go and what is the fastest way to complete it?",
                            "now"));
                    }
                } else if (!prev->second && q.complete) {
                    if (canEmit(WatchKind::QuestCompleted, nowSeconds)) {
                        alerts.push_back(makeAlert(
                            WatchKind::QuestCompleted,
                            "Quest complete: " + q.title,
                            (ctx.tracked && !q.turnIn.empty() ? q.turnIn : std::string("Ready to turn in.")),
                            "I just completed \"" + q.title +
                                "\". Where do I turn it in and is there a follow-up quest?",
                            "now"));
                    }
                }
            }
            lastQuests_ = std::move(curQuests);
        }
    }

    for (const auto& i : ctx.insights) {
        const WatchKind kind = i.death ? WatchKind::PlayerDeath : WatchKind::Danger;
        if (canEmit(kind, nowSeconds)) alerts.push_back(makeAlert(kind, i.title, i.detail, i.ask, "now"));
    }
    if (!initializedLog_) {
        initializedLog_ = true;
        lastTotalLogLines_ = totalLogLines;
        return alerts;
    }

    if (totalLogLines > lastTotalLogLines_ && !ctx.recentCombat.empty()) {
        const std::uint64_t delta = totalLogLines - lastTotalLogLines_;
        const std::size_t n = ctx.recentCombat.size();
        const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(delta, n));
        const std::size_t start = n - count;
        const std::string pLower = lower(playerName_);

        int burstDamage = 0, burstShown = 0;
        std::string burstSource;
        std::string burstTime;

        for (std::size_t i = start; i < n; ++i) {
            const auto& e = ctx.recentCombat[i];

            const std::string dest = lower(e.dest);
            const bool onMe = !pLower.empty() && (dest == pLower || dest.rfind(pLower + "-", 0) == 0);  // logs append -Realm
            if (e.event == "UNIT_DIED" && onMe) {
                if (ctx.tracked) continue;
                if (canEmit(WatchKind::PlayerDeath, nowSeconds)) {
                    const std::string where = !ctx.logZone.empty() ? ctx.logZone : lastZone_;
                    alerts.push_back(makeAlert(
                        WatchKind::PlayerDeath,
                        "Player died",
                        where.empty() ? "Check combat log for killing blow." : ("In " + where),
                        "I just died" + (where.empty() ? std::string() : (" in " + where)) +
                            ". Based on my recent combat log, what killed me and how can I avoid it?",
                        e.time));
                }
            } else if (e.event == "ENCOUNTER_START" || e.event == "ENCOUNTER_END") {
                if (canEmit(WatchKind::BossEncounter, nowSeconds)) {
                    const bool started = (e.event == "ENCOUNTER_START");
                    const std::string boss = !e.source.empty() ? e.source : (!e.dest.empty() ? e.dest : "Boss");
                    alerts.push_back(makeAlert(
                        WatchKind::BossEncounter,
                        std::string(started ? "Encounter started: " : "Encounter ended: ") + boss,
                        started ? "Boss fight active" : "Encounter finished",
                        started ? ("Boss encounter \"" + boss + "\" just started. Give me 3 bullet-point tactics.")
                                : ("Boss encounter \"" + boss + "\" just ended. Quick recap from the combat log?"),
                        e.time));
                }
            } else if (onMe) {
                const CombatDetail d = decodeCombatEvent(e);
                int dmg = static_cast<int>(std::min(d.amount, 100000000LL));
                const int shown = dmg;
                // Scale spikes to health when the log reports it.
                if (d.maxHp > 0 && d.infoGuid == d.dstGuid) dmg = static_cast<int>(dmg * 4LL * spikeThreshold_ / d.maxHp);
                if (dmg > 0) {
                    burstDamage += dmg; burstShown += shown;
                    if (!e.source.empty()) burstSource = e.source;
                    burstTime = e.time;
                    if (dmg >= spikeThreshold_ && canEmit(WatchKind::DamageSpike, nowSeconds)) {
                        alerts.push_back(makeAlert(
                            WatchKind::DamageSpike,
                            "Damage spike: " + std::to_string(shown),
                            burstSource.empty() ? "Heavy incoming hit" : ("From " + burstSource),
                            "I just took a " + std::to_string(shown) + " damage hit" +
                                (burstSource.empty() ? std::string() : (" from " + burstSource)) +
                                ". What ability is that and how do I mitigate it?",
                            e.time));
                        burstDamage = burstShown = 0;
                    }
                }
            }
        }

        if (burstDamage >= static_cast<int>(spikeThreshold_ * 1.5) && canEmit(WatchKind::DamageSpike, nowSeconds)) {
            alerts.push_back(makeAlert(
                WatchKind::DamageSpike,
                "Damage burst: " + std::to_string(burstShown),
                burstSource.empty() ? "Rapid incoming damage" : ("From " + burstSource),
                "I just took " + std::to_string(burstShown) + " rapid damage" +
                    (burstSource.empty() ? std::string() : (" from " + burstSource)) +
                    ". How should I handle this pull?",
                burstTime));
        }
    }
    lastTotalLogLines_ = totalLogLines;
    return alerts;
}

}  // namespace hv
