#include "chat_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace hv {

namespace {

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// "Name-Realm" -> "name"
std::string baseName(std::string s) {
    s = trim(s);
    if (!s.empty() && s.front() == '[') s.erase(s.begin());
    if (!s.empty() && s.back() == ']') s.pop_back();
    const auto dash = s.find('-');
    if (dash != std::string::npos) s = s.substr(0, dash);
    return lower(trim(s));
}

bool bracketName(const std::string& s, std::size_t from, std::string& name) {
    const auto a = s.find('[', from);
    if (a == std::string::npos) return false;
    const auto b = s.find(']', a);
    if (b == std::string::npos) return false;
    name = s.substr(a + 1, b - a - 1);
    return true;
}

bool parseSignedInt(const std::string& s, int& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    out = static_cast<int>(v);
    return true;
}

// Parses the log line header before "[HV..." and enforces ownName ownership.
bool parseHeaderAndCheckOwn(const std::string& rawHead, const std::string& ownName,
                            std::string& sender, std::string& channel, bool& outgoing) {
    const std::string head = stripChatEscapes(rawHead);
    sender.clear();
    channel.clear();
    outgoing = false;

    const auto to = head.find(" To ");
    if (to != std::string::npos) {
        outgoing = true;
        if (!bracketName(head, to, sender)) {
            const auto colon = head.find(':', to + 4);
            if (colon != std::string::npos) sender = trim(head.substr(to + 4, colon - (to + 4)));
        }
    } else {
        std::size_t pos = 0;
        std::size_t chanEnd = std::string::npos;
        while (true) {
            const auto a = head.find('[', pos);
            if (a == std::string::npos) break;
            const auto b = head.find(']', a);
            if (b == std::string::npos) break;
            const std::string cand = head.substr(a + 1, b - a - 1);
            const auto dot = cand.find(". ");
            if (dot != std::string::npos && dot > 0 &&
                std::all_of(cand.begin(), cand.begin() + static_cast<std::ptrdiff_t>(dot),
                            [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
                channel = trim(cand.substr(dot + 2));
                chanEnd = b + 1;
            } else {
                sender = cand;
            }
            pos = b + 1;
        }
        // Forever writes "[5. bgm1234] Oda: ..." without brackets around sender.
        if (sender.empty() && chanEnd != std::string::npos) {
            const auto colon = head.rfind(':');
            if (colon != std::string::npos && colon > chanEnd) {
                sender = trim(head.substr(chanEnd, colon - chanEnd));
            }
        }
    }

    const std::string own = baseName(ownName);
    if (outgoing) {
        if (!own.empty() && !sender.empty() && baseName(sender) != own) return false;
    } else {
        if (own.empty() || sender.empty() || baseName(sender) != own) return false;
    }
    return true;
}

}  // namespace

std::string stripChatEscapes(const std::string& s) {
    std::string o;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '|' || i + 1 >= s.size()) { o += s[i]; continue; }
        const char n = s[i + 1];
        if (n == '|') { o += '|'; ++i; }
        else if (n == 'c' && i + 9 < s.size()) { i += 9; }
        else if (n == 'r') { ++i; }
        else if (n == 'H') {
            const auto h = s.find("|h", i + 2);
            if (h == std::string::npos) { ++i; continue; }
            i = h + 1;
        } else if (n == 'h') { ++i; }
        else if (n == 'T') {
            const auto e = s.find("|t", i + 2);
            if (e == std::string::npos) { ++i; continue; }
            i = e + 1;
        } else if (n == 'K') {
            ++i;
        } else if (n == 'k') { ++i; }
        else if (n == 'n') { ++i; }
        else o += s[i];
    }
    return o;
}

bool parseChatLogControl(const std::string& rawLine, const std::string& ownName, GameControl& out) {
    out = {};
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    const std::string prefix = "[HV:";
    const auto t = line.find(prefix);
    if (t == std::string::npos) return false;
    const auto close = line.find(']', t);
    if (close == std::string::npos) return false;

    std::string spec = trim(line.substr(t + prefix.size(), close - (t + prefix.size())));
    NormalizedRect rect;
    const auto at = spec.find('@');
    if (at != std::string::npos) {
        parseNormalizedRect(trim(spec.substr(at + 1)), rect);
        spec = trim(spec.substr(0, at));
    }
    const std::string low = lower(spec);

    GameControl ctrl;
    ctrl.dockRect = rect;
    if (low == "panel=open") {
        ctrl.kind = GameControlKind::PanelOpen;
    } else if (low == "panel=close") {
        ctrl.kind = GameControlKind::PanelClose;
    } else if (low == "dock=on") {
        ctrl.kind = GameControlKind::DockOn;
    } else if (low == "dock=off") {
        ctrl.kind = GameControlKind::DockOff;
    } else if (low.rfind("nudge=", 0) == 0) {
        const std::string rest = low.substr(6);
        const auto comma = rest.find(',');
        if (comma == std::string::npos) return false;
        int dx = 0, dy = 0;
        if (!parseSignedInt(trim(rest.substr(0, comma)), dx) ||
            !parseSignedInt(trim(rest.substr(comma + 1)), dy)) {
            return false;
        }
        ctrl.kind = GameControlKind::Nudge;
        ctrl.nudgeX = std::clamp(dx, -2000, 2000);
        ctrl.nudgeY = std::clamp(dy, -2000, 2000);
    } else {
        return false;
    }

    bool outgoing = false;
    if (!parseHeaderAndCheckOwn(line.substr(0, t), ownName, ctrl.sender, ctrl.channel, outgoing)) {
        return false;
    }
    out = std::move(ctrl);
    return true;
}

bool parseChatLogQuestion(const std::string& rawLine, const std::string& ownName, GameQuestion& out) {
    out = {};
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    const std::string prefix = "[HV";
    const auto t = line.find(prefix);
    if (t == std::string::npos) return false;
    const auto close = line.find(']', t);
    if (close == std::string::npos) return false;

    std::string bot;
    std::string qtag;
    NormalizedRect dockRect;
    if (line[t + 3] == ':') {
        std::string spec = trim(line.substr(t + 4, close - t - 4));
        // Reject control markers (panel=..., dock=..., nudge=...) from being parsed as questions.
        if (spec.find('=') != std::string::npos) return false;
        const auto at = spec.find('@');
        if (at != std::string::npos) {
            parseNormalizedRect(trim(spec.substr(at + 1)), dockRect);
            spec = trim(spec.substr(0, at));
        }
        const auto hash = spec.find('#');
        if (hash != std::string::npos) {
            bot = lower(trim(spec.substr(0, hash)));
            qtag = lower(trim(spec.substr(hash + 1)));
        } else {
            bot = lower(spec);
        }
    } else if (line[t + 3] == '#') {
        std::string spec = trim(line.substr(t + 4, close - t - 4));
        const auto at = spec.find('@');
        if (at != std::string::npos) {
            parseNormalizedRect(trim(spec.substr(at + 1)), dockRect);
            spec = trim(spec.substr(0, at));
        }
        qtag = lower(spec);
    } else if (line[t + 3] == '@') {
        parseNormalizedRect(trim(line.substr(t + 4, close - t - 4)), dockRect);
    } else if (t + 3 != close) {
        return false;
    }

    const std::string question = trim(stripChatEscapes(line.substr(close + 1)));
    if (question.empty()) return false;

    std::string sender;
    std::string channel;
    bool outgoing = false;
    if (!parseHeaderAndCheckOwn(line.substr(0, t), ownName, sender, channel, outgoing)) {
        return false;
    }

    out.bot = bot;
    out.tag = qtag;
    out.question = question;
    out.sender = sender;
    out.channel = channel;
    out.outgoing = outgoing;
    out.dockRect = dockRect;
    return true;
}

ChatLogTail::ChatLogTail(std::filesystem::path file) : file_(std::move(file)) {}

std::vector<std::string> ChatLogTail::poll() {
    std::vector<std::string> lines;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file_, ec)) { exists_ = false; return lines; }
    exists_ = true;
    const std::uintmax_t size = std::filesystem::file_size(file_, ec);
    if (ec) return lines;
    if (!primed_) {
        primed_ = true;
        offset_ = size;
        return lines;
    }
    if (size < offset_) { offset_ = 0; partial_.clear(); }
    if (size == offset_) return lines;

    std::ifstream in(file_, std::ios::binary);
    if (!in) return lines;
    in.seekg(static_cast<std::streamoff>(offset_));
    std::string buf(static_cast<std::size_t>(std::min<std::uintmax_t>(size - offset_, 1u << 20)), '\0');
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    buf.resize(static_cast<std::size_t>(in.gcount()));
    offset_ += buf.size();

    partial_ += buf;
    std::size_t start = 0;
    while (true) {
        const auto nl = partial_.find('\n', start);
        if (nl == std::string::npos) break;
        lines.push_back(partial_.substr(start, nl - start));
        start = nl + 1;
    }
    partial_.erase(0, start);
    if (partial_.size() > 8192) partial_.clear();
    return lines;
}

}  // namespace hv

