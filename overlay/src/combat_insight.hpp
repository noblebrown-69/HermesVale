#pragma once
// Turns raw combat-log lines and addon snapshots into a compact session
// summary, live quest progress, a per-character journal and debrief prompts.

#include <deque>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "combat_log.hpp"
#include "saved_vars.hpp"

namespace hv {

constexpr std::size_t kCombatSummaryCap = 600;
constexpr std::size_t kJournalCap = 8192;
constexpr std::size_t kDebriefCap = 2600;

struct Hit { long long amount = 0; std::string spell, source; bool crit = false; };

struct Fight {
    long long start = 0, end = 0;
    std::map<std::string, long long> dealtTo, takenFrom;
    std::set<std::string> foes;
    long long dealt = 0, taken = 0;
    std::vector<Hit> hits;           // biggest hits taken, largest first
    Hit lastHit;
    int lowPct = -1, mobLevel = 0;
    bool died = false;
    bool shared = false;             // a group member landed kills alongside
    std::string zone;
    std::string target() const;
};

struct Mishap { long long at = 0; std::string mob, zone, cause; bool died = true; };
struct MobStats { long long kills = 0, fights = 0, secs = 0, dealt = 0, taken = 0, deaths = 0, close = 0; };
struct SessionRow { long long start = 0, end = 0, kills = 0, fights = 0, deaths = 0; int level = 0; long long group = 0; };
// What a debrief told the bot, kept to check its reply after the session ends.
struct DebriefCheck { std::string facts; long long deaths = 0; std::vector<std::string> omitted; };
struct Insight { bool death = false; std::string title, detail, ask; };

std::string objectiveLabel(const Objective& o);   // "Defias Trapper"
std::string questProgress(const Quest& q);        // "6/15 Defias Trapper, 2/5 Red Linen Goods"
std::string turnInHint(const Quest& q, const std::vector<QuestEntry>& data);  // only from data, never guessed
std::string journalFileName(const std::string& character);
std::string debriefProblem(const DebriefCheck& c, const std::string& reply);  // "" when the reply fits the facts
std::string debriefCorrection(const DebriefCheck& c, const std::string& problem);
std::string stripPvpCloser(const std::string& reply);
// "" picks <hermes profile>/knowledge/live when that knowledge base exists,
// else a per-user data folder. "off" disables the journal.
std::filesystem::path resolveJournalDir(const std::string& configured, const std::string& profile, const std::string& keyFile);

class CombatTracker {
public:
    void configure(const std::filesystem::path& journalDir, std::vector<QuestEntry> data);
    void setNotBefore(long long epoch) { notBefore_ = epoch; }   // older history is not this session
    void setLive(bool live) { live_ = live; }                    // no insights while replaying

    void setSnapshot(const Snapshot& s);
    void applyLiveState(const std::string& payload, long long now);
    void feed(const CombatEvent& e);
    void tick(long long now);
    void endSession();

    const Snapshot& view() const { return view_; }
    std::string summary() const;
    std::string debriefPrompt() const;
    DebriefCheck debriefCheck() const;
    bool worthDebrief(bool automatic) const;
    // A finished session's lines are not replayed after a restart.
    void setDebriefed(bool on) { if ((debriefed_ = on) && session_.end > debriefMark_) { debriefMark_ = session_.end; dirty_ = true; } }
    bool debriefed() const { return debriefed_; }
    long long lastActivity() const { return lastActivity_; }
    long long deathsBy(const std::string& mob) const;

    std::filesystem::path journalPath() const;
    std::string journalRef() const;
    std::string journalText() const;
    bool save();
    std::vector<Insight> takeInsights();

private:
    void rebuild();
    void closeFight();
    void noteDeath(long long at);
    void absorbXp(long long at);
    void load();
    void resetSession();
    std::string zone() const;
    std::string debriefFacts(std::set<std::string>& listed) const;

    std::filesystem::path dir_;
    std::vector<QuestEntry> data_;
    long long notBefore_ = 0, mark_ = 0, debriefMark_ = 0, lastActivity_ = 0;
    bool live_ = true, debriefed_ = false, dirty_ = false;
    Snapshot base_, view_;
    int liveLevel_ = 0;                                 // from the addon this run, else remembered in the journal
    bool liveNow_ = false;
    std::string me_, logZone_;
    std::map<long long, std::vector<std::string>> liveCounts_;
    std::map<long long, long long> settled_;            // quest -> time of live counts
    std::deque<std::pair<std::string, long long>> recentKills_;

    Fight cur_, last_;
    bool inFight_ = false, haveLast_ = false;
    SessionRow session_;
    std::map<std::string, long long> kills_;
    std::deque<std::string> credited_;
    std::set<std::string> engaged_, doneBefore_, warned_;
    std::vector<Mishap> mishaps_;
    std::vector<Hit> topHits_;                          // biggest hit per mob and spell this session
    std::set<std::string> groupMobs_;
    long long allyKill_ = 0;                            // last killing blow by a group member
    std::map<std::string, MobStats> sessionMobs_;       // "mob|zone"
    std::map<std::string, XpRow> sessionXp_;
    std::vector<Insight> insights_;

    std::map<std::string, MobStats> mobs_;
    std::map<std::string, XpRow> xp_, xpSeen_;
    std::vector<Mishap> history_;
    std::vector<SessionRow> sessions_;
};

}  // namespace hv
