#include "combat_log.hpp"

#include "wow_paths.hpp"

#include <algorithm>
#include <chrono>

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
