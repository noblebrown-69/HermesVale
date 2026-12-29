#include "chat_bridge.hpp"

#include <algorithm>
#include <cctype>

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

// Text between the first '[' and the matching ']' after position from.
bool bracketName(const std::string& s, std::size_t from, std::string& name) {
    const auto a = s.find('[', from);
    if (a == std::string::npos) return false;
    const auto b = s.find(']', a);
    if (b == std::string::npos) return false;
    name = s.substr(a + 1, b - a - 1);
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
        else if (n == 'H') {  // |Hlink|hvisible|h -> visible
            const auto h = s.find("|h", i + 2);
            if (h == std::string::npos) { ++i; continue; }
            i = h + 1;
        } else if (n == 'h') { ++i; }
        else if (n == 'T') {  // texture
            const auto e = s.find("|t", i + 2);
            if (e == std::string::npos) { ++i; continue; }
            i = e + 1;
        } else if (n == 'K') {  // |Kp1|k
            ++i;
        } else if (n == 'k') { ++i; }
        else if (n == 'n') { ++i; }
        else o += s[i];
    }
    return o;
}

bool parseChatLogQuestion(const std::string& rawLine, const std::string& ownName, GameQuestion& out) {
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    const std::string tag = "[HV";
    const auto t = line.find(tag);
    if (t == std::string::npos) return false;
    const auto close = line.find(']', t);
    if (close == std::string::npos) return false;
    std::string bot;
    const std::size_t after = t + tag.size();
    if (after < close && line[after] == ':') bot = lower(trim(line.substr(after + 1, close - after - 1)));
    else if (after != close) return false;
    const std::string question = trim(stripChatEscapes(line.substr(close + 1)));
    if (question.empty()) return false;

    // Header is everything before the tag; the sender lives there.
    const std::string head = line.substr(0, t);
    std::string sender;
    bool outgoing = false;
    const auto to = head.find(" To ");
    const auto arrow = head.find("To |Hplayer");
    if (to != std::string::npos || arrow != std::string::npos) {
        outgoing = true;
        bracketName(head, to != std::string::npos ? to : arrow, sender);
    } else {
        // "<sender> whispers:", "[5. Chan] <sender>:", etc. Use the last
        // bracketed name in the header, skipping channel names ("5. Name").
        std::size_t pos = 0;
        while (true) {
            const auto a = head.find('[', pos);
            if (a == std::string::npos) break;
            const auto b = head.find(']', a);
            if (b == std::string::npos) break;
            const std::string cand = head.substr(a + 1, b - a - 1);
            if (cand.find(". ") == std::string::npos) sender = cand;
            pos = b + 1;
        }
    }

    const std::string own = baseName(ownName);
    if (outgoing) {
        // The player wrote it. If the target is known and is someone else,
        // it is not a bridge message.
        if (!own.empty() && !sender.empty() && baseName(sender) != own) return false;
    } else {
        if (own.empty() || sender.empty() || baseName(sender) != own) return false;
    }

    out.bot = bot;
    out.question = question;
    out.sender = sender;
    out.outgoing = outgoing;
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
    if (size < offset_) { offset_ = 0; partial_.clear(); }  // truncated or rotated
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
