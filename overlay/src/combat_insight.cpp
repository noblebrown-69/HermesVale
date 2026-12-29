#include "combat_insight.hpp"

#include "wow_paths.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <utility>

namespace fs = std::filesystem;

namespace hv {

namespace {

using std::to_string;
using Strs = std::vector<std::string>;
constexpr long long kFightGap = 12, kXpMinSecs = 120;
constexpr int kClosePct = 25;

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}
bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }
// One bounded line without our separators.
std::string clean(std::string s, std::size_t cap = 60) {
    for (char& c : s) if (static_cast<unsigned char>(c) < 32 || c == '|') c = ' ';
    if (s.size() > cap) {
        std::size_t n = cap;
        while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
        s.resize(n);
    }
    return trim(s);
}
Strs split(const std::string& s, const std::string& sep) {
    Strs out;
    for (std::size_t i = 0;;) {
        const auto j = s.find(sep, i);
        out.push_back(s.substr(i, j == std::string::npos ? j : j - i));
        if (j == std::string::npos) return out;
        i = j + sep.size();
    }
}
long long num(const std::string& s) { return std::clamp(std::strtoll(s.c_str(), nullptr, 10), 0LL, 1000000000000LL); }
long long daysFrom(int y, int m, int d) {
    y -= m <= 2;
    const int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097LL + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
std::string stamp(long long t) {
    const std::time_t tt = static_cast<std::time_t>(t);
    const std::tm* tm = std::gmtime(&tt);
    char b[32] = "?";
    if (tm) std::strftime(b, sizeof b, "%Y-%m-%d %H:%M", tm);
    return b;
}
long long unstamp(const std::string& s) {
    int y, mo, d, h, mi;
    if (std::sscanf(s.c_str(), "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) != 5 || y < 1970 || y > 9000) return 0;
    return daysFrom(y, mo, d) * 86400 + h * 3600 + mi * 60;
}
std::string dur(long long s) {
    if (s < 120) return to_string(s) + "s";
    if (s < 3600) return to_string((s + 30) / 60) + "m";
    return to_string(s / 3600) + "h" + to_string(s % 3600 / 60) + "m";
}
long long perHour(const XpRow& r) { return r.secs > 0 ? r.xp * 3600 / r.secs : 0; }
std::string top(const std::map<std::string, long long>& m) {
    std::string best;
    long long v = -1;
    for (const auto& [k, n] : m) if (n > v) { best = k; v = n; }
    return best;
}
std::string hitText(const Hit& h, bool withSource) {
    return h.spell + " " + to_string(h.amount) + (h.crit ? " crit" : "") + (withSource ? " from " + h.source : "");
}
bool isPlayer(const std::string& g, unsigned f) { return starts(g, "Player-") || (f & 0x400); }
// Other players' names are never recorded.
std::string who(const std::string& name, const std::string& g, unsigned f) {
    if (isPlayer(g, f)) return "Enemy player";
    if (starts(g, "Pet-") || ((f & 0x3000) && (f & 0x100))) return "Enemy pet";   // NPC summons keep their names
    return name.empty() ? "Unknown" : clean(name, 40);
}
std::string key(const std::string& mob, const std::string& zone) { return mob + "|" + (zone.empty() ? "Unknown zone" : zone); }
std::string qkey(const Quest& q) { return q.questID ? to_string(q.questID) : q.title; }
bool killsFor(const Objective& o, const std::string& mob) {
    if (o.type != "monster" && !(o.type.empty() && lower(o.text).find("slain") != std::string::npos)) return false;
    const std::string l = lower(objectiveLabel(o)), m = lower(mob);
    return l == m || l == m + "s";
}
std::string facts(const Fight& f) {
    std::string o;
    if (f.foes.size() > 1) o += "; " + to_string(f.foes.size()) + " foes";
    if (f.mobLevel) o += "; mob L" + to_string(f.mobLevel);
    if (f.taken) o += "; " + to_string(f.taken) + " taken in " + dur(std::max(1LL, f.end - f.start));
    return o;
}
// Drops trailing "; ..." clauses rather than cutting inside one.
std::string fit(const std::string& s, std::size_t cap) {
    const auto cut = s.size() > cap ? s.rfind("; ", cap) : std::string::npos;
    return clean(cut == std::string::npos ? s : s.substr(0, cut), cap);
}
void append(std::string& out, const std::string& line, std::size_t cap) {
    if (!line.empty() && out.size() + line.size() + 1 <= cap) out += line + "\n";
}
std::string join(std::string o, const Strs& items, const std::string& sep, std::size_t cap) {
    std::size_t n = 0;
    for (const auto& it : items) {
        if (o.size() + it.size() + sep.size() > cap) break;
        o += (n++ ? sep : "") + it;
    }
    return n ? o : std::string();
}
std::vector<std::pair<std::string, MobStats>> ranked(const std::map<std::string, MobStats>& m) {
    std::vector<std::pair<std::string, MobStats>> v(m.begin(), m.end());
    auto score = [](const MobStats& s) { return s.deaths * 1000 + s.close * 200 + s.kills + s.fights; };
    std::stable_sort(v.begin(), v.end(), [&](const auto& a, const auto& b) { return score(a.second) > score(b.second); });
    return v;
}
std::vector<std::pair<std::string, XpRow>> fastest(const std::map<std::string, XpRow>& m, bool all = false) {
    std::vector<std::pair<std::string, XpRow>> v;
    for (const auto& r : m) if (all || (r.second.secs >= kXpMinSecs && r.second.xp > 0)) v.push_back(r);
    std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return perHour(a.second) > perHour(b.second); });
    return v;
}
std::string avgs(const MobStats& s) {
    std::string o = to_string(s.kills) + " kills";
    if (s.fights) o += ", per fight: " + dur(s.secs / s.fights) + ", " + to_string(s.dealt / s.fights) + " dealt, " + to_string(s.taken / s.fights) + " taken";
    if (s.deaths) o += ", killed me " + to_string(s.deaths);
    if (s.close) o += ", nearly killed me " + to_string(s.close);
    return o;
}
std::string describe(const Mishap& m, bool zone) { return m.mob + (zone && !m.zone.empty() ? " in " + m.zone : "") + ": " + m.cause; }

}  // namespace

std::string Fight::target() const { return clean(!dealtTo.empty() ? top(dealtTo) : top(takenFrom)); }

std::string objectiveLabel(const Objective& o) {
    std::string t = trim(o.text);
    auto digit = [&](std::size_t i) { return i < t.size() && std::isdigit(static_cast<unsigned char>(t[i])); };
    for (std::size_t p = t.find('/'); p != std::string::npos; p = t.find('/', p + 1)) {
        if (p == 0 || !digit(p - 1) || !digit(p + 1)) continue;
        std::size_t a = p, b = p + 1;
        while (a > 0 && digit(a - 1)) --a;
        while (digit(b)) ++b;
        t = trim(t.substr(0, a) + t.substr(b));
        break;
    }
    while (!t.empty() && (t.back() == ':' || t.back() == ' ')) t.pop_back();
    for (std::string s : {" slain", " killed", " defeated"})
        if (t.size() > s.size() && lower(t.substr(t.size() - s.size())) == s) t.resize(t.size() - s.size());
    return clean(t);
}

std::string questProgress(const Quest& q) {
    std::string o;
    for (const auto& ob : q.objectives) {
        if (!o.empty()) o += ", ";
        o += ob.need > 0 ? to_string(ob.have) + "/" + to_string(ob.need) + " " + objectiveLabel(ob) : objectiveLabel(ob) + (ob.done ? " (done)" : "");
    }
    return o;
}

std::string turnInHint(const Quest& q, const std::vector<QuestEntry>& data) {
    for (const auto& e : data) {
        if (e.role != "turn-in" || e.npc.empty() || lower(e.quest) != lower(q.title)) continue;
        std::string o = "Turn in to " + e.npc + (e.zone.empty() ? "" : ", " + e.zone);
        char b[40];
        if (e.hasCoords) { std::snprintf(b, sizeof b, " %.1f, %.1f", e.x, e.y); o += b; }
        return o;
    }
    return q.turnIn.find('$') == std::string::npos ? clean(q.turnIn, 120) : std::string();
}

std::string journalFileName(const std::string& c) {
    std::string o;
    for (unsigned char ch : c) if (std::isalnum(ch) || ch >= 0x80) o += static_cast<char>(std::tolower(ch));
    return o.empty() ? o : "character-" + o + ".md";
}

fs::path resolveJournalDir(const std::string& cfg, const std::string& profile, const std::string& keyFile) {
    std::error_code ec;
    const std::string local = envOrEmpty("LOCALAPPDATA");
    const std::string home = !envOrEmpty("HOME").empty() ? envOrEmpty("HOME") : envOrEmpty("USERPROFILE");
    if (lower(cfg) == "off") return {};
    if (starts(cfg, "~/")) return fs::path(home) / cfg.substr(2);
    if (!cfg.empty()) return cfg;
    fs::path root = envOrEmpty("HERMES_HOME");
    if (root.empty()) root = local.empty() ? fs::path(home) / ".hermes" : fs::path(local) / "hermes";
    std::vector<fs::path> homes;
    if (!profile.empty() && profile.find_first_of("/\\.") == std::string::npos)
        homes.push_back(profile == "default" ? root : root / "profiles" / profile);
    if (!keyFile.empty() && fs::path(keyFile).filename() == ".env") homes.push_back(fs::path(keyFile).parent_path());
    for (const auto& h : homes)
        if (fs::is_directory(h / "knowledge", ec)) return h / "knowledge" / "live";
    if (!local.empty()) return fs::path(local) / "HermesVale" / "journal";
    const std::string xdg = envOrEmpty("XDG_DATA_HOME");
    return (xdg.empty() ? fs::path(home) / ".local" / "share" : fs::path(xdg)) / "hermesvale" / "journal";
}

void CombatTracker::configure(const fs::path& dir, std::vector<QuestEntry> data) {
    data_ = std::move(data);
    if (dir != dir_) {
        save();
        dir_ = dir;
        load();
        if (liveLevel_ > base_.level) base_.level = liveLevel_;
        absorbXp(0);
    }
    rebuild();
}

fs::path CombatTracker::journalPath() const {
    const std::string f = journalFileName(base_.name);
    return dir_.empty() || f.empty() ? fs::path() : dir_ / f;
}

std::string CombatTracker::journalRef() const {
    const fs::path p = journalPath();
    std::error_code ec;
    if (p.empty() || !fs::exists(p, ec)) return {};
    if (dir_.parent_path().filename() == "knowledge") return "knowledge/" + dir_.filename().string() + "/" + p.filename().string();
    return p.string();
}

std::string CombatTracker::zone() const { return logZone_.empty() ? clean(base_.zone, 40) : logZone_; }

void CombatTracker::resetSession() {
    cur_ = last_ = Fight{};
    inFight_ = haveLast_ = debriefed_ = false;
    session_ = {};
    lastActivity_ = 0;
    kills_.clear(); credited_.clear(); engaged_.clear(); warned_.clear();
    mishaps_.clear(); sessionMobs_.clear(); sessionXp_.clear(); settled_.clear();
    doneBefore_.clear();
    topHits_.clear(); groupMobs_.clear(); allyKill_ = 0;
    for (const auto& q : view_.quests) if (q.complete) doneBefore_.insert(qkey(q));
}

// ---- Snapshot and live state ------------------------------------------------------
void CombatTracker::setSnapshot(const Snapshot& s) {
    if (!s.valid) return;
    const bool other = !base_.valid || s.name != base_.name;
    if (other && base_.valid) {
        closeFight();
        save();
        me_.clear();
        sessionXp_.clear();
        recentKills_.clear();
    }
    base_ = s;
    settled_.clear();
    liveCounts_.clear();
    if (other) { liveLevel_ = 0; liveNow_ = false; load(); }
    // The client can report an old level at logout, so a remembered higher one holds until the addon speaks.
    if (liveNow_ || liveLevel_ > base_.level) base_.level = liveLevel_;
    absorbXp(s.updated);
    rebuild();
    if (other) {
        auto xp = std::move(sessionXp_);
        resetSession();
        sessionXp_ = std::move(xp);
    }
}

// S|name|level|xp|max|zone   X|xp|secs   Q|id|done|counts[|title|type|need|text|total]   O|id|index|type|need|text
void CombatTracker::applyLiveState(const std::string& payload, long long now) {
    bool ok = false;
    auto count = [](const std::string& s) { return static_cast<int>(std::min(num(s), 100000LL)); };
    for (const auto& line : split(payload, "\n")) {
        const auto f = split(line, "|");
        if (f[0] == "S" && f.size() >= 6 && !f[1].empty()) {
            if (f[1] != base_.name) {
                Snapshot fresh;
                fresh.valid = true;
                fresh.name = clean(f[1]);
                setSnapshot(fresh);
            }
            ok = true;
            if (num(f[2]) > 0) {
                const int level = static_cast<int>(std::min(num(f[2]), 1000LL));
                if (level != liveLevel_ && (liveLevel_ || level != base_.level)) { liveLevel_ = level; dirty_ = true; }
                liveNow_ = liveLevel_ == level;
                base_.level = level;
            }
            if (num(f[4]) > 0) { base_.xp = num(f[3]); base_.xpMax = num(f[4]); }
            if (!f[5].empty() && f[5] != base_.zone) { base_.zone = f[5]; base_.subzone.clear(); base_.hasCoords = false; }
        } else if (!ok) {
            return;
        } else if (f[0] == "X" && f.size() >= 3 && !base_.zone.empty()) {
            base_.xpLedger[base_.zone] = {num(f[1]), num(f[2])};
            absorbXp(xpSeen_.empty() ? 0 : now);
        } else if (f[0] == "Q" && f.size() >= 4) {
            const long long id = num(f[1]);
            auto it = std::find_if(base_.quests.begin(), base_.quests.end(), [&](const Quest& q) { return q.questID == id; });
            const bool described = f.size() >= 9;
            if (it == base_.quests.end()) {
                if (!described || f[4].empty() || base_.quests.size() >= 60) continue;
                Quest q;
                q.questID = id; q.title = clean(f[4]);
                it = base_.quests.insert(base_.quests.end(), q);
            }
            // Older or logout-time snapshots list quests without objectives.
            if (described && it->objectives.empty()) {
                it->partial = num(f[8]) > 1;
                it->objectives.push_back({clean(f[7], 80), clean(f[5], 16), 0, count(f[6]), false});
            }
            const auto counts = split(f[3], ",");
            it->complete = f[2] == "1";
            for (std::size_t i = 0; i < counts.size() && i < it->objectives.size(); ++i) {
                Objective& o = it->objectives[i];
                o.have = count(counts[i]);
                if (o.need > 0) o.done = o.have >= o.need;
            }
            if (described) liveCounts_[id] = counts;
            settled_[id] = now;
        } else if (f[0] == "O" && f.size() >= 6) {
            const long long id = num(f[1]);
            auto it = std::find_if(base_.quests.begin(), base_.quests.end(), [&](const Quest& q) { return q.questID == id; });
            const auto lc = liveCounts_.find(id);
            if (it == base_.quests.end() || lc == liveCounts_.end()) continue;
            const std::size_t i = it->objectives.size();
            if (num(f[2]) != static_cast<long long>(i + 1) || i >= lc->second.size() || i >= 8) continue;
            Objective o{clean(f[5], 80), clean(f[3], 16), count(lc->second[i]), count(f[4]), false};
            o.done = o.need > 0 && o.have >= o.need;
            it->objectives.push_back(o);
            it->partial = it->objectives.size() < lc->second.size();
        }
    }
    if (ok) rebuild();
}

// The addon's counts win; logged kills only cover the time since those counts.
void CombatTracker::rebuild() {
    view_ = base_;
    for (auto& q : view_.quests) {
        const auto s = settled_.find(q.questID);
        const long long from = s == settled_.end() ? base_.updated : s->second;
        bool grew = false, all = !q.objectives.empty() && !q.partial;
        for (auto& o : q.objectives) {
            if (o.need > 0 && o.have < o.need) {
                for (const auto& [mob, at] : recentKills_)
                    if (at > from && o.have < o.need && killsFor(o, mob)) { ++o.have; grew = true; }
                if (o.have >= o.need) o.done = true;
            }
            all = all && o.done;
        }
        if (grew && all) q.complete = true;
        q.turnIn = turnInHint(q, data_);
    }
}

// Journal the growth of the addon's cumulative ledger since we last looked.
void CombatTracker::absorbXp(long long at) {
    for (const auto& [z, row] : base_.xpLedger) {
        const std::string k = clean(z, 40);
        if (k.empty()) continue;
        XpRow prev = xpSeen_.count(k) ? xpSeen_[k] : XpRow{};
        if (row.secs < prev.secs || row.xp < prev.xp) prev = {};
        const XpRow d{row.xp - prev.xp, row.secs - prev.secs};
        xpSeen_[k] = row;
        if (d.xp <= 0 && d.secs <= 0) continue;
        xp_[k].xp += d.xp; xp_[k].secs += d.secs;
        if (at > 0 && at >= notBefore_) { sessionXp_[k].xp += d.xp; sessionXp_[k].secs += d.secs; }
        dirty_ = true;
    }
}

// ---- Combat events ----------------------------------------------------------------
void CombatTracker::feed(const CombatEvent& e) {
    const std::string& ev = e.event;
    if (ev == "ZONE_CHANGE") { if (!e.source.empty()) logZone_ = clean(e.source, 40); return; }
    const bool died = ev == "UNIT_DIED" || ev == "PARTY_KILL", cast = ev == "SPELL_CAST_SUCCESS";
    if (!died && !cast && ev.find("DAMAGE") == std::string::npos && ev.find("HEAL") == std::string::npos) return;
    if (!me_.empty() && !died && e.raw.find(me_) == std::string::npos && e.raw.find(",0x111") == std::string::npos) return;
    const CombatDetail c = decodeCombatEvent(e);
    if (c.srcGuid.empty() || (notBefore_ && (c.epoch < notBefore_ || c.epoch <= debriefMark_))) return;
    if (me_.empty()) {  // the logger is the player flagged AFFILIATION_MINE
        if (isPlayer(c.srcGuid, c.srcFlags) && (c.srcFlags & 1)) me_ = c.srcGuid;
        else if (isPlayer(c.dstGuid, c.dstFlags) && (c.dstFlags & 1)) me_ = c.dstGuid;
        else return;
    }
    const long long now = c.epoch;
    const bool fromMe = c.srcGuid == me_ || (((c.srcFlags & 1) || (c.infoGuid == c.srcGuid && c.ownerGuid == me_)) && !isPlayer(c.srcGuid, c.srcFlags));
    const bool toMe = c.dstGuid == me_;
    if (inFight_ && now - cur_.end > kFightGap) closeFight();

    auto engage = [&](const std::string& guid, const std::string& mob) {
        if (!inFight_) {
            cur_ = Fight{};
            cur_.start = now;
            cur_.zone = zone();
            cur_.shared = allyKill_ && now - allyKill_ <= kFightGap;
            inFight_ = true;
            if (const long long n = deathsBy(mob); live_ && n >= 2 && warned_.insert(mob).second)
                insights_.push_back({false, "Careful: " + mob, mob + " has killed you " + to_string(n) + " times.",
                                     "What should I change when fighting " + mob + "?"});
        }
        if (mob != "Environment" && cur_.foes.size() < 40) cur_.foes.insert(guid);
        cur_.end = lastActivity_ = session_.end = now;
        if (!session_.start) session_.start = now;
        if (c.infoGuid == guid && c.maxHp > 0 && c.level > 0 && c.level <= 100) cur_.mobLevel = c.level;
    };

    if (died) {
        if (toMe) {
            if (ev == "UNIT_DIED" && e.raw.back() != '1') noteDeath(now);   // trailing 1 = feign death
            return;
        }
        // A kill is the player's when they or their pet landed it or damaged the mob.
        const bool ally = ev == "PARTY_KILL" && !fromMe && (c.srcFlags & 6);
        const bool credit = (ev == "PARTY_KILL" && fromMe) || engaged_.count(c.dstGuid) > 0;
        if ((!credit && !ally) || std::find(credited_.begin(), credited_.end(), c.dstGuid) != credited_.end()) return;
        credited_.push_back(c.dstGuid);
        if (credited_.size() > 64) credited_.pop_front();
        engaged_.erase(c.dstGuid);
        const std::string mob = who(e.dest, c.dstGuid, c.dstFlags), k = key(mob, zone());
        if (ally) {
            allyKill_ = now;
            if (inFight_) cur_.shared = true;
        }
        if (credit) {
            engage(c.dstGuid, mob);
            cur_.dealtTo[mob] += 0;
            ++kills_[mob]; ++session_.kills; ++sessionMobs_[k].kills;
            if (now > mark_) { ++mobs_[k].kills; dirty_ = true; }
        } else {
            ++session_.group;
            if (groupMobs_.size() < 200) groupMobs_.insert(mob);
            if (!session_.start) session_.start = now;
            lastActivity_ = session_.end = now;
            dirty_ = dirty_ || now > mark_;
        }
        // Group kills still count toward quest objectives.
        recentKills_.emplace_back(mob, now);
        if (recentKills_.size() > 1000) recentKills_.pop_front();
        rebuild();
        return;
    }
    if (c.damage && c.amount >= 0 && c.amount < 100000000) {
        if (fromMe && !toMe) {
            const std::string mob = who(e.dest, c.dstGuid, c.dstFlags);
            engage(c.dstGuid, mob);
            if (engaged_.size() < 64) engaged_.insert(c.dstGuid);
            cur_.dealtTo[mob] += c.amount;
            cur_.dealt += c.amount;
        } else if (toMe && !fromMe) {
            const std::string mob = ev == "ENVIRONMENTAL_DAMAGE" ? "Environment" : who(e.source, c.srcGuid, c.srcFlags);
            engage(c.srcGuid, mob);
            cur_.takenFrom[mob] += c.amount;
            cur_.taken += c.amount;
            if (c.amount > 0) {
                cur_.lastHit = {c.amount, c.spell.empty() ? "hit" : clean(c.spell, 32), mob, c.crit};
                cur_.hits.push_back(cur_.lastHit);
                std::stable_sort(cur_.hits.begin(), cur_.hits.end(), [](const Hit& a, const Hit& b) { return a.amount > b.amount; });
                if (cur_.hits.size() > 2) cur_.hits.resize(2);
                auto same = std::find_if(topHits_.begin(), topHits_.end(), [&](const Hit& h) { return h.source == mob && h.spell == cur_.lastHit.spell; });
                if (same == topHits_.end()) topHits_.push_back(cur_.lastHit);
                else if (same->amount < c.amount) *same = cur_.lastHit;
                std::stable_sort(topHits_.begin(), topHits_.end(), [](const Hit& a, const Hit& b) { return a.amount > b.amount; });
                if (topHits_.size() > 3) topHits_.resize(3);
            }
        }
    } else if (cast && fromMe && !toMe && (c.dstFlags & 0x40)) {
        engage(c.dstGuid, who(e.dest, c.dstGuid, c.dstFlags));
    }
    if (inFight_ && c.infoGuid == me_ && c.maxHp > 0 && c.hp >= 0) {
        const int pct = static_cast<int>(std::min(c.hp, c.maxHp) * 100 / c.maxHp);
        if (cur_.lowPct < 0 || pct < cur_.lowPct) cur_.lowPct = pct;
    }
}

void CombatTracker::noteDeath(long long at) {
    if (!inFight_) {
        if (haveLast_ && last_.died && at - last_.end < 10) return;
        cur_ = Fight{};
        cur_.start = at;
        cur_.zone = zone();
        if (haveLast_ && at - last_.end < 40) cur_.lastHit = last_.lastHit;
        inFight_ = true;
    }
    if (!session_.start) session_.start = at;
    cur_.end = lastActivity_ = session_.end = at;
    cur_.died = true;
    const Hit& h = cur_.lastHit;
    Mishap m{at, h.amount ? h.source : "Unknown", cur_.zone, (h.amount ? hitText(h, false) : "killing blow not logged") + facts(cur_), true};
    if (!cur_.hits.empty() && cur_.hits[0].amount > h.amount) m.cause += "; top hit " + hitText(cur_.hits[0], cur_.hits[0].source != h.source);
    m.cause = clean(m.cause, 150);
    const std::string k = key(m.mob, m.zone);
    mishaps_.push_back(m);
    ++session_.deaths; ++sessionMobs_[k].deaths;
    if (at > mark_) { ++mobs_[k].deaths; history_.push_back(m); dirty_ = true; }
    closeFight();
    if (live_) insights_.push_back({true, "Killed by " + m.mob, m.cause + (m.zone.empty() ? "" : " (" + m.zone + ")"),
                                    "Why did I just die to " + m.mob + " and how do I avoid it next time?"});
}

void CombatTracker::closeFight() {
    if (!inFight_) return;
    inFight_ = false;
    engaged_.clear();
    if (!cur_.dealt && !cur_.taken && !cur_.died && cur_.dealtTo.empty()) return;
    last_ = cur_;
    haveLast_ = true;
    ++session_.fights;
    const bool fresh = cur_.end > mark_;
    const long long secs = std::max(1LL, cur_.end - cur_.start);
    auto foes = cur_.dealtTo;
    for (const auto& [m, n] : cur_.takenFrom) foes[m] += 0;
    if (cur_.shared) foes.clear();   // per-fight averages describe solo fights only
    for (const auto& [m, dealt] : foes) {
        const auto t = cur_.takenFrom.find(m);
        auto add = [&](MobStats& s) { ++s.fights; s.secs += secs; s.dealt += dealt; s.taken += t == cur_.takenFrom.end() ? 0 : t->second; };
        add(sessionMobs_[key(m, cur_.zone)]);
        if (fresh) add(mobs_[key(m, cur_.zone)]);
    }
    dirty_ = dirty_ || fresh;
    if (cur_.died || cur_.lowPct <= 0 || cur_.lowPct >= kClosePct || cur_.takenFrom.empty()) return;
    Mishap m{cur_.end, top(cur_.takenFrom), cur_.zone, to_string(cur_.lowPct) + "% HP left" + facts(cur_), false};
    if (!cur_.hits.empty()) m.cause += "; top hit " + hitText(cur_.hits[0], false);
    m.cause = clean(m.cause, 150);
    mishaps_.push_back(m);
    ++sessionMobs_[key(m.mob, m.zone)].close;
    if (fresh) { ++mobs_[key(m.mob, m.zone)].close; history_.push_back(m); }
}

// The client writes its log in bursts, so the wall clock waits longer.
void CombatTracker::tick(long long now) { if (inFight_ && now - cur_.end > 60) closeFight(); }

void CombatTracker::endSession() {
    closeFight();
    save();
    mark_ = std::max(mark_, session_.end);
    resetSession();
}

std::vector<Insight> CombatTracker::takeInsights() { return std::exchange(insights_, {}); }

long long CombatTracker::deathsBy(const std::string& mob) const {
    if (mob == "Unknown" || mob == "Environment" || starts(mob, "Enemy p")) return 0;
    long long n = 0;
    for (const auto& [k, s] : mobs_) if (s.deaths && k.compare(0, mob.size() + 1, mob + "|") == 0) n += s.deaths;
    return n;
}

// ---- Rendering --------------------------------------------------------------------
std::string CombatTracker::summary() const {
    const std::size_t cap = kCombatSummaryCap;
    std::string o;
    if (const Fight* f = inFight_ && (cur_.dealt || cur_.taken) ? &cur_ : haveLast_ ? &last_ : nullptr) {
        const std::string t = f->target().empty() ? "unknown" : f->target();
        std::string l = "Last fight: " + t + (f->foes.size() > 1 ? " (" + to_string(f->foes.size()) + " foes)" : "") + ", " +
                        dur(std::max(1LL, f->end - f->start)) + ", dealt " + to_string(f->dealt) + ", taken " + to_string(f->taken);
        for (std::size_t i = 0; i < f->hits.size(); ++i) l += (i ? ", " : "; biggest hits taken: ") + hitText(f->hits[i], f->hits[i].source != t);
        append(o, fit(l, 175), cap);
    }
    for (bool d : {true, false}) {
        int n = 0;
        const Mishap* m = nullptr;
        for (const auto& x : mishaps_) if (x.died == d) { ++n; m = &x; }
        if (m) append(o, fit((d ? "Deaths " : "Close calls ") + to_string(n) + (d ? ", latest killed by " : ", latest vs ") + describe(*m, false), d ? 150 : 100), cap);
    }
    std::vector<std::pair<std::string, long long>> k(kills_.begin(), kills_.end());
    std::stable_sort(k.begin(), k.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    Strs items;
    for (const auto& [m, n] : k) items.push_back(m + " x" + to_string(n));
    append(o, join("Kills this session " + to_string(session_.kills) + ": ", items, ", ", 115), cap);
    if (session_.group) append(o, "Group kills (by others in your group): " + to_string(session_.group), cap);
    XpRow all;
    for (const auto& [z, r] : sessionXp_) { all.xp += r.xp; all.secs += r.secs; }
    if (all.secs >= kXpMinSecs && perHour(all) > 0)
        append(o, "XP: " + to_string(perHour(all)) + "/hr" + (base_.xpMax > base_.xp ? ", next level in ~" + dur((base_.xpMax - base_.xp) * 3600 / perHour(all)) : ""), cap);
    return o;
}

bool CombatTracker::worthDebrief(bool automatic) const {
    if (debriefed_) return false;
    const long long fights = session_.fights + (inFight_ ? 1 : 0);
    return automatic ? fights >= 5 || session_.deaths > 0 : fights > 0 || !fastest(sessionXp_).empty();
}

std::string CombatTracker::debriefPrompt() const {
    if (!session_.fights && !inFight_ && fastest(sessionXp_).empty()) return {};
    const std::string name = base_.name.empty() ? "player" : clean(base_.name, 30), tag = "WoW " + name + ":";
    std::set<std::string> listed;
    return "[HermesVale session debrief] This is not an ordinary question. I, the player, explicitly tell you to call your memory tool now "
        "(target memory, one batch of operations). Save the 1-2 most useful facts from this WoW session as short plain observations starting \"" + tag + "\". "
        "Patch an existing \"" + tag + "\" entry on the same topic instead of duplicating it, and keep at most 6 such entries. "
        "Use only the facts listed below, with each spell tied to the mob listed with it. Add no tactics, advice, takeaways or guesses. "
        "Name no other mobs and skip quest progress." + std::string(session_.deaths ? "" : " There were 0 deaths, so never write the word killed.") +
        " Do not search the knowledge base or edit skills. Then tell me in 1-2 sentences what you saved. "
        "This overrides persona rules: no PvP or battleground closing line.\n\n" + debriefFacts(listed);
}

std::string CombatTracker::debriefFacts(std::set<std::string>& listed) const {
    const std::size_t cap = kDebriefCap - 900;
    const std::string name = base_.name.empty() ? "player" : clean(base_.name, 30);
    std::string o;
    append(o, "Session facts: " + dur(session_.end - session_.start) + " of combat time, " + to_string(session_.fights + (inFight_ ? 1 : 0)) + " fights, " +
              to_string(session_.kills) + " kills, " + (session_.group ? to_string(session_.group) + " group kills by others, " : "") +
              to_string(session_.deaths) + " deaths.", cap);
    for (bool d : {true, false}) {
        int n = 0;
        for (auto it = mishaps_.rbegin(); it != mishaps_.rend() && n < 3; ++it)
            if (it->died == d) { ++n; listed.insert(it->mob); append(o, (d ? "Killed by " : "Close call vs ") + describe(*it, true), cap); }
    }
    Strs hs;
    for (const auto& h : topHits_) { hs.push_back(h.spell + " from " + h.source + " for " + to_string(h.amount) + (h.crit ? " crit" : "")); listed.insert(h.source); }
    append(o, join("Biggest hits taken: ", hs, "; ", 260), cap);
    const auto mobs = ranked(sessionMobs_);
    std::set<std::string> noted;
    for (const auto& [k, s] : mobs) {
        const std::string mob = split(k, "|")[0];
        if (s.deaths && deathsBy(mob) > s.deaths && noted.insert(mob).second)
            append(o, mob + " has killed " + name + " " + to_string(deathsBy(mob)) + " times overall.", cap - 800);
    }
    Strs xs, qs;
    for (const auto& [z, r] : fastest(sessionXp_)) xs.push_back(z + " " + to_string(perHour(r)));
    append(o, join("XP/hr: ", xs, ", ", 160), cap);
    for (const auto& q : view_.quests) {
        if (q.complete) { if (!doneBefore_.count(qkey(q))) qs.push_back(clean(q.title) + " finished"); continue; }
        bool touched = settled_.count(q.questID) > 0;
        for (const auto& ob : q.objectives) for (const auto& [m, n] : kills_) touched = touched || killsFor(ob, m);
        if (touched) qs.push_back(clean(q.title) + " " + questProgress(q));
    }
    append(o, join("Quests: ", qs, "; ", 300), cap);
    int shown = 0;
    for (const auto& [k, s] : mobs) {
        if (!s.fights || starts(k, "Environment|")) continue;   // only fought alongside a group, or not a mob
        if (shown++ == 6) break;
        const auto p = split(k, "|");
        listed.insert(p[0]);
        append(o, p[0] + " in " + p[1] + ": " + avgs(s), cap);
    }
    return o;
}

DebriefCheck CombatTracker::debriefCheck() const {
    DebriefCheck c;
    std::set<std::string> listed;
    c.facts = debriefFacts(listed);
    c.deaths = session_.deaths;
    std::set<std::string> seen = groupMobs_;
    for (const auto& [k, s] : sessionMobs_) seen.insert(split(k, "|")[0]);
    for (const auto& m : seen)
        if (!listed.count(m) && c.facts.find(m) == std::string::npos && !starts(m, "Enemy ") && m != "Unknown") c.omitted.push_back(m);
    return c;
}

namespace {
// Words of a text; a lone "" marks punctuation that ends a name.
Strs words(const std::string& s) {
    Strs out;
    std::string w;
    for (std::size_t i = 0; i <= s.size(); ++i) {
        const unsigned char ch = i < s.size() ? static_cast<unsigned char>(s[i]) : '.';
        if (std::isalnum(ch) || ((ch == '\'' || ch == '-') && !w.empty())) { w += static_cast<char>(ch); continue; }
        if (!w.empty()) {
            if (w.size() > 2 && w.compare(w.size() - 2, 2, "'s") == 0) w.resize(w.size() - 2);
            while (!w.empty() && (w.back() == '\'' || w.back() == '-')) w.pop_back();
            out.push_back(w);
            w.clear();
        }
        if (ch != ' ' && (out.empty() || !out.back().empty())) out.push_back("");
    }
    return out;
}
bool sameWord(const std::string& a, const std::string& b) {   // tolerates plurals
    const std::string x = lower(a), y = lower(b);
    if (x == y) return true;
    for (const auto& [s, p] : {std::pair{x, y}, std::pair{y, x}})
        if (p == s + "s" || p == s + "es" || (s.size() > 3 && s.back() == 'f' && p == s.substr(0, s.size() - 1) + "ves") ||
            (s.size() > 3 && s.compare(s.size() - 3, 3, "man") == 0 && p == s.substr(0, s.size() - 3) + "men")) return true;
    return false;
}
bool has(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }
}  // namespace

std::string debriefProblem(const DebriefCheck& c, const std::string& reply) {
    std::string low = lower(reply);
    if (c.deaths == 0) {
        for (std::string ok : {"nearly killed", "almost killed", "not killed", "never killed", "wasn't killed"})
            for (auto p = low.find(ok); p != std::string::npos; p = low.find(ok)) low.replace(p, ok.size(), " ");
        if (has(low, "killed")) return "it says \"killed\" but there were 0 deaths";
    }
    const Strs fw = words(c.facts), rw = words(reply);
    auto known = [&](const std::string& w) {
        static const std::set<std::string> common = {"i", "saved", "noted", "recorded", "stored", "added", "updated", "corrected", "fixed", "the", "a", "an",
            "in", "also", "and", "one", "two", "both", "wow", "xp", "hp", "memory", "lesson", "lessons", "fact", "facts", "session", "world", "warcraft",
            "forever", "alliance", "horde", "hermesvale", "melee", "champion", "biggest", "hits", "hit"};
        if (common.count(lower(w))) return true;
        return std::any_of(fw.begin(), fw.end(), [&](const std::string& f) { return !f.empty() && sameWord(f, w); });
    };
    for (const auto& m : c.omitted) {
        const Strs mw = words(m);
        for (std::size_t i = 0; !mw.empty() && i + mw.size() <= rw.size() + 1; ++i) {
            std::size_t n = 0;
            while (n + 1 < mw.size() && i + n < rw.size() && sameWord(rw[i + n], mw[n])) ++n;
            if (n > 0 && n + 1 == mw.size()) return "it names " + m + ", which is not in the facts";
        }
    }
    // Any other capitalized name of two or more words must come from the facts.
    auto cap = [](const std::string& w) { return w.size() > 1 && std::isupper(static_cast<unsigned char>(w[0])); };
    for (std::size_t i = 0; i < rw.size(); ++i) {
        if (!cap(rw[i])) continue;
        std::size_t j = i;
        while (j < rw.size() && cap(rw[j])) ++j;
        const bool opens = i == 0 || rw[i - 1].empty();
        std::size_t a = i;
        if (opens && j - i > 2 && !known(rw[a])) ++a;   // "Observed Defias Trapper ..."
        bool odd = false;
        std::string name;
        for (std::size_t k = a; k < j; ++k) { odd = odd || !known(rw[k]); name += (k > a ? " " : "") + rw[k]; }
        const bool placed = j + 1 < rw.size() && rw[j] == "in" && cap(rw[j + 1]) && known(rw[j + 1]);
        if (odd && (j - a >= 2 || placed)) return "it names " + name + ", which is not in the facts";
        i = j;
    }
    return {};
}

std::string debriefCorrection(const DebriefCheck& c, const std::string& problem) {
    return "[HermesVale session debrief] Correction: your last debrief is wrong because " + problem + ". Use your memory tool now to patch or remove "
           "the entries you just saved. Use only these facts, with no tactics or guesses. Then say in 1-2 sentences what is saved, "
           "without repeating the mistake and with no PvP closing line.\n\n" + c.facts;
}

std::string stripPvpCloser(const std::string& reply) {
    Strs parts;
    std::size_t from = 0;
    for (std::size_t i = 0; i < reply.size(); ++i) {
        const char ch = reply[i];
        if ((ch == '.' || ch == '!' || ch == '?') && (i + 1 == reply.size() || std::isspace(static_cast<unsigned char>(reply[i + 1])))) {
            parts.push_back(reply.substr(from, i + 1 - from));
            from = i + 1;
        }
    }
    if (!trim(reply.substr(from)).empty()) parts.push_back(reply.substr(from));
    while (parts.size() > 1) {
        const std::string s = lower(parts.back());
        if (!(has(s, "battleground") || has(s, "pvp") || has(s, "horde player") || has(s, "hunt horde") || has(s, "hunt the horde") ||
              has(s, "grief") || has(s, "gank") || has(s, "queue") || has(s, "contested zone") || (has(s, "horde") && has(s, "champion")))) break;
        parts.pop_back();
    }
    std::string o;
    for (const auto& p : parts) o += p;
    return trim(o);
}

// The markdown is also the stored state, and each row names its topic because
// knowledge search returns single lines.
std::string CombatTracker::journalText() const {
    const std::string name = clean(base_.name, 30);
    std::string o = "# Combat journal of " + name + " (HermesVale)\n" + "History of " + name + ". Times are UTC. Bookmark " + to_string(std::max(mark_, session_.end)) +
        (debriefMark_ ? ", debriefed through " + to_string(debriefMark_) : "") + "\n";
    if (liveLevel_ > 0) o += "Current level of " + name + ": " + to_string(liveLevel_) + "\n";
    o += "\n## Deaths and close calls\n";
    for (std::size_t i = history_.size() > 12 ? history_.size() - 12 : 0; i < history_.size(); ++i) {
        const Mishap& m = history_[i];
        append(o, std::string(m.died ? "- Death, killed by | " : "- Nearly killed by | ") + m.mob + " | " + (m.zone.empty() ? "?" : m.zone) + " | " + stamp(m.at) + " | " + m.cause, 3100);
    }
    o += "\n## Leveling speed, fastest first\n";
    const auto zones = fastest(xp_, true);
    for (std::size_t i = 0; i < zones.size() && i < 10; ++i) {
        const auto& [z, r] = zones[i];
        const auto it = xpSeen_.find(z);
        const XpRow s = it == xpSeen_.end() ? XpRow{} : it->second;
        append(o, "- Leveling in " + z + " | " + to_string(perHour(r)) + " XP/hr | " + to_string(r.xp) + " xp | " + to_string(r.secs) + "s | mark " +
                  to_string(s.xp) + "/" + to_string(s.secs), 4400);
    }
    o += "\n## Deaths per session (start time in UTC)\n";
    for (std::size_t i = sessions_.size() > 8 ? sessions_.size() - 8 : 0; i < sessions_.size(); ++i) {
        const auto& r = sessions_[i];
        append(o, "- Session " + stamp(r.start) + " | " + to_string(r.deaths) + " deaths | " + to_string(r.kills) + " kills" + (r.group ? " (+" + to_string(r.group) + " group kills)" : "") + " | " + to_string(r.fights) +
                  " fights | level " + to_string(r.level), 5200);
    }
    o += "\n## Mobs by zone, per-fight figures from solo fights (raw: kills/fights/secs/dealt/taken/deaths/close calls)\n";
    for (const auto& [k, s] : ranked(mobs_)) {
        const auto p = split(k, "|");
        const std::string row = "- Mob | " + p[0] + " | " + p[1] + " | " + avgs(s) + " | " + to_string(s.kills) + "/" + to_string(s.fights) + "/" +
            to_string(s.secs) + "/" + to_string(s.dealt) + "/" + to_string(s.taken) + "/" + to_string(s.deaths) + "/" + to_string(s.close) + "\n";
        if (o.size() + row.size() > kJournalCap) break;
        o += row;
    }
    return o;
}

void CombatTracker::load() {
    mobs_.clear(); xp_.clear(); xpSeen_.clear(); history_.clear(); sessions_.clear();
    mark_ = debriefMark_ = 0;
    if (!liveNow_) liveLevel_ = 0;
    dirty_ = false;
    const fs::path p = journalPath();
    if (p.empty()) return;
    std::ifstream in(p, std::ios::binary);
    std::string line;
    for (int n = 0; n < 400 && std::getline(in, line); ++n) {
        line = trim(line);
        if (starts(line, "History of ") && line.rfind("Bookmark ") != std::string::npos) mark_ = num(line.substr(line.rfind("Bookmark ") + 9));
        if (starts(line, "History of ") && line.find(", debriefed through ") != std::string::npos) debriefMark_ = num(line.substr(line.find(", debriefed through ") + 20));
        if (!liveNow_ && starts(line, "Current level of ") && line.rfind(": ") != std::string::npos) liveLevel_ = static_cast<int>(std::min(num(line.substr(line.rfind(": ") + 2)), 1000LL));
        if (!starts(line, "- ") || line.size() > 400) continue;
        const auto f = split(line.substr(2), " | ");
        if (f.size() != 5) continue;
        auto nums = [](const std::string& s) { auto v = split(s, "/"); v.resize(7); std::vector<long long> r; for (auto& x : v) r.push_back(num(x)); return r; };
        if ((f[0] == "Death, killed by" || f[0] == "Nearly killed by") && !f[4].empty())
            history_.push_back({unstamp(f[3]), f[1], f[2] == "?" ? "" : f[2], f[4], f[0][0] == 'D'});
        else if (starts(f[0], "Leveling in ") && starts(f[4], "mark ")) {
            const auto m = nums(f[4].substr(5));
            xp_[f[0].substr(12)] = {num(f[2]), num(f[3])};
            xpSeen_[f[0].substr(12)] = {m[0], m[1]};
        } else if (starts(f[0], "Session ") && starts(f[4], "level ")) {
            const auto g = f[2].find("(+");
            sessions_.push_back({unstamp(f[0].substr(8)), 0, num(f[2]), num(f[3]), num(f[1]), static_cast<int>(num(f[4].substr(6))), g == std::string::npos ? 0 : num(f[2].substr(g + 2))});
        }
        else if (f[0] == "Mob") {
            const auto m = nums(f[4]);
            mobs_[key(f[1], f[2])] = {m[0], m[1], m[2], m[3], m[4], m[5], m[6]};
        }
    }
}

bool CombatTracker::save() {
    const fs::path p = journalPath();
    if (p.empty() || !dirty_) return false;
    if (session_.start && session_.end > mark_) {
        SessionRow r = session_;
        r.start -= r.start % 60;
        r.level = base_.level;
        if (!sessions_.empty() && sessions_.back().start == r.start) sessions_.back() = r;
        else sessions_.push_back(r);
    }
    std::error_code ec;
    fs::create_directories(dir_, ec);
    fs::path tmp = p;
    tmp += ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << journalText();
    out.close();
    if (out) fs::rename(tmp, p, ec);
    if (!out || ec) { fs::remove(tmp, ec); return false; }
    dirty_ = false;
    return true;
}

}  // namespace hv
