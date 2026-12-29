#include "combat_log.hpp"

#include "wow_paths.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace fs = std::filesystem;

namespace hv {

namespace {

constexpr std::size_t kMaxLine = 4096;
constexpr std::size_t kMaxReadPerPoll = 4u * 1024u * 1024u;
constexpr long long kLiveSeconds = 15;

long long nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string unquote(std::string s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    if (s == "nil") s.clear();
    return s;
}

long long toInt(const std::string& s) { return std::strtoll(s.c_str(), nullptr, 10); }
unsigned toHex(const std::string& s) { return static_cast<unsigned>(std::strtoul(s.c_str(), nullptr, 16)); }
bool isGuid(const std::string& s) {
    if (s == "0000000000000000") return true;
    return !s.empty() && s[0] >= 'A' && s[0] <= 'Z' && s.find('-') != std::string::npos;
}
// "12/29/2026 00:14:07.805-7" or "12/29 00:14:07.805" (local time, this year)
long long stampEpoch(const std::string& stamp) {
    int mo = 0, d = 0, y = 0, h = 0, mi = 0, sec = 0, used = 0;
    if (std::sscanf(stamp.c_str(), "%d/%d/%d %d:%d:%d%n", &mo, &d, &y, &h, &mi, &sec, &used) != 6) {
        y = 0;
        if (std::sscanf(stamp.c_str(), "%d/%d %d:%d:%d%n", &mo, &d, &h, &mi, &sec, &used) != 5) return 0;
    }
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    if (y && y < 100) y += 2000;
    std::size_t i = static_cast<std::size_t>(used);
    if (i < stamp.size() && stamp[i] == '.')
        for (++i; i < stamp.size() && stamp[i] >= '0' && stamp[i] <= '9';) ++i;
    if (y >= 1970 && i < stamp.size() && (stamp[i] == '+' || stamp[i] == '-')) {
        const int yy = y - (mo <= 2), era = yy / 400, yoe = yy - era * 400;
        const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        const long long days = era * 146097LL + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
        return days * 86400 + h * 3600 + mi * 60 + sec - static_cast<long long>(std::strtod(stamp.c_str() + i, nullptr) * 3600);
    }
    std::tm tm{};
    tm.tm_mon = mo - 1; tm.tm_mday = d; tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = sec; tm.tm_isdst = -1;
    if (!y) {
        const std::time_t now = std::time(nullptr);
        const std::tm* cur = std::localtime(&now);
        y = cur ? cur->tm_year + 1900 - (mo > cur->tm_mon + 2 ? 1 : 0) : 2026;
    }
    tm.tm_year = y - 1900;
    return static_cast<long long>(std::mktime(&tm));
}

}  // namespace

std::vector<std::string> splitCombatFields(const std::string& payload) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    for (std::size_t i = 0; i < payload.size(); ++i) {
        const char c = payload[i];
        if (quoted) {
            cur += c;
            if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
            cur += c;
        } else if (c == ',') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

bool parseCombatLogLine(const std::string& line, CombatEvent& out) {
    // Format: "<date> <time>  EVENT,field,field,..."  (two spaces before EVENT;
    // older clients use "<month>/<day> <time>", newer ones add the year).
    std::size_t sep = line.find("  ");
    if (sep == std::string::npos) return false;
    const std::string stamp = line.substr(0, sep);
    std::size_t body = line.find_first_not_of(' ', sep);
    if (body == std::string::npos) return false;

    // Time is the last whitespace-separated token of the stamp, without millis.
    std::string time = stamp;
    if (const auto sp = stamp.find_last_of(' '); sp != std::string::npos) time = stamp.substr(sp + 1);
    if (const auto dot = time.find('.'); dot != std::string::npos) time = time.substr(0, dot);

    std::string payload = line.substr(body);
    while (!payload.empty() && (payload.back() == '\r' || payload.back() == '\n')) payload.pop_back();
    if (payload.empty()) return false;

    const auto fields = splitCombatFields(payload);
    out = CombatEvent{};
    out.time = time;
    out.event = fields.empty() ? std::string() : fields[0];
    if (fields.size() > 2) out.source = unquote(fields[2]);
    if (fields.size() > 6) out.dest = unquote(fields[6]);
    out.raw = line.size() > kMaxLine ? line.substr(0, kMaxLine) : line;
    while (!out.raw.empty() && (out.raw.back() == '\r' || out.raw.back() == '\n')) out.raw.pop_back();
    return !out.event.empty();
}

CombatDetail decodeCombatEvent(const CombatEvent& e) {
    CombatDetail c;
    const auto sep = e.raw.find("  ");
    if (sep == std::string::npos) return c;
    c.epoch = stampEpoch(e.raw.substr(0, sep));
    const auto body = e.raw.find_first_not_of(' ', sep);
    if (body == std::string::npos) return c;
    const auto f = splitCombatFields(e.raw.substr(body));
    if (f.size() < 9) return c;
    c.srcGuid = f[1]; c.srcFlags = toHex(f[3]);
    c.dstGuid = f[5]; c.dstFlags = toHex(f[7]);
    const std::string& ev = e.event;
    const bool swing = ev.rfind("SWING_", 0) == 0, env = ev == "ENVIRONMENTAL_DAMAGE";
    const bool prefixed = ev.rfind("SPELL_", 0) == 0 || ev.rfind("RANGE_", 0) == 0 || ev == "DAMAGE_SHIELD" || ev == "DAMAGE_SPLIT";
    std::size_t i = prefixed ? 12 : 9;
    if ((!swing && !env && !prefixed) || f.size() < i) return c;
    c.spell = prefixed ? unquote(f[10]) : swing ? "Melee" : "";
    if (i < f.size() && isGuid(f[i])) {  // advanced block: guid, owner, hp, maxHp, ..., x, y, map, facing, level
        auto isFloat = [&](std::size_t k) { return k < f.size() && f[k].find('.') != std::string::npos; };
        std::size_t x = i + 4;
        while (x < f.size() && x < i + 22 && !(isFloat(x) && isFloat(x + 1))) ++x;
        if (!isFloat(x) || !isFloat(x + 1) || x + 4 >= f.size()) return c;
        c.infoGuid = f[i]; c.ownerGuid = f[i + 1];
        c.hp = toInt(f[i + 2]); c.maxHp = toInt(f[i + 3]);
        c.level = static_cast<int>(toInt(f[x + 4]));
        i = x + 5;
    }
    if (env && i < f.size()) c.spell = unquote(f[i++]);
    if (i >= f.size()) return c;
    c.damage = ev == "SWING_DAMAGE" || ev == "SPELL_DAMAGE" || ev == "SPELL_PERIODIC_DAMAGE" ||
               ev == "RANGE_DAMAGE" || ev == "DAMAGE_SHIELD" || ev == "DAMAGE_SPLIT" || env;
    if (!c.damage) return c;
    c.amount = toInt(f[i]);
    // Newer layouts insert baseAmount after amount.
    const std::size_t n = f.size() - i - ((f.back() == "ST" || f.back() == "AOE") ? 1 : 0);
    const std::size_t crit = i + (n >= 10 ? 7 : 6);
    c.crit = crit < f.size() && f[crit] == "1";
    return c;
}

CombatLogTail::CombatLogTail(fs::path logsDir, std::size_t capacity)
    : logsDir_(std::move(logsDir)), capacity_(capacity ? capacity : 1) {}

void CombatLogTail::openNewest() {
    std::error_code ec;
    fs::path newest;
    fs::file_time_type newestTime{};
    if (fs::is_directory(logsDir_, ec)) {
        for (const auto& e : fs::directory_iterator(logsDir_, ec)) {
            if (!e.is_regular_file(ec) || !isCombatLogName(e.path())) continue;
            const auto t = fs::last_write_time(e.path(), ec);
            if (newest.empty() || t > newestTime ||
                (t == newestTime && e.path().filename().string() > newest.filename().string())) {
                newest = e.path();
                newestTime = t;
            }
        }
    }
    if (newest.empty() || newest == file_) return;

    // Rotation: a newer log appeared. Finish the old one first, then switch.
    if (in_.is_open()) readAppended();
    in_.close();
    in_.clear();
    file_ = newest;
    offset_ = 0;
    partial_.clear();
    in_.open(file_, std::ios::binary);
}

std::size_t CombatLogTail::readAppended() {
    if (file_.empty()) return 0;
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(file_, ec);
    if (ec) return 0;
    if (size < offset_) {  // truncated or rewritten in place: start over
        offset_ = 0;
        partial_.clear();
    }
    if (size == offset_) return 0;
    if (!in_.is_open()) {
        in_.clear();
        in_.open(file_, std::ios::binary);
        if (!in_) return 0;
    }
    in_.clear();
    in_.seekg(static_cast<std::streamoff>(offset_));

    std::size_t added = 0;
    std::uintmax_t remaining = std::min<std::uintmax_t>(size - offset_, kMaxReadPerPoll);
    std::string chunk(static_cast<std::size_t>(remaining), '\0');
    in_.read(chunk.data(), static_cast<std::streamsize>(remaining));
    const auto got = static_cast<std::size_t>(in_.gcount());
    chunk.resize(got);
    offset_ += got;

    partial_ += chunk;
    std::size_t start = 0;
    while (true) {
        const auto nl = partial_.find('\n', start);
        if (nl == std::string::npos) break;
        const std::string line = partial_.substr(start, nl - start);
        start = nl + 1;
        CombatEvent ev;
        if (!parseCombatLogLine(line, ev)) continue;
        if (ev.event == "ZONE_CHANGE") {
            const auto fields = splitCombatFields(ev.raw.substr(ev.raw.find("  ") + 2));
            if (fields.size() > 2 && !unquote(fields[2]).empty()) zone_ = unquote(fields[2]);
        }
        if (sink_) sink_(ev);
        ring_.push_back(std::move(ev));
        if (ring_.size() > capacity_) ring_.pop_front();
        ++added;
        ++total_;
    }
    partial_.erase(0, start);
    if (partial_.size() > kMaxLine * 4) partial_.clear();  // runaway line without newline
    if (added) lastGrowth_ = nowSeconds();
    return added;
}

std::size_t CombatLogTail::poll() {
    // Rescan the folder for a newer file every few polls, and always if none.
    if (file_.empty() || ++pollsSinceScan_ >= 4) {
        pollsSinceScan_ = 0;
        openNewest();
    }
    const std::size_t added = readAppended();
    live_ = !file_.empty() && lastGrowth_ != 0 && nowSeconds() - lastGrowth_ <= kLiveSeconds;
    return added;
}

}  // namespace hv
