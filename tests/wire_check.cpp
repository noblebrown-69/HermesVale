// Reads "WIRE" lines emitted by the Lua addon harness and checks that the
// C++ chat_bridge parser accepts every one with the expected fields.
#include "chat_bridge.hpp"
#include <iostream>
#include <cctype>
#include <sstream>
#include <string>
static bool isChan(const std::string& c) {
    if (c.size() != 10 || c.rfind("hv", 0) != 0) return false;
    for (size_t i = 2; i < c.size(); ++i) if (!std::isxdigit(static_cast<unsigned char>(c[i]))) return false;
    return true;
}
static bool isHex6(const std::string& t) {
    if (t.size() != 6) return false;
    for (char ch : t) if (!std::isxdigit(static_cast<unsigned char>(ch))) return false;
    return true;
}
static bool isRect(const std::string& t) {
    if (t.empty() || t[0] != 64) return false;
    int commas = 0;
    for (size_t i = 1; i < t.size(); ++i) {
        if (t[i] == 44) ++commas;
        else if (!std::isdigit(static_cast<unsigned char>(t[i]))) return false;
    }
    return commas == 3;
}
static bool matchQuestion(const std::string& msg, std::string& bot, std::string& tag, bool& hasRect, std::string& question) {
    if (msg.rfind("[HV:", 0) != 0) return false;
    const auto close = msg.find(93);
    if (close == std::string::npos || close + 2 > msg.size() || msg[close + 1] != 32) return false;
    std::string spec = msg.substr(4, close - 4);
    question = msg.substr(close + 2);
    hasRect = false;
    const auto at = spec.find(64);
    if (at != std::string::npos) {
        if (!isRect(spec.substr(at))) return false;
        hasRect = true;
        spec = spec.substr(0, at);
    }
    const auto hash = spec.find(35);
    if (hash == std::string::npos) return false;
    bot = spec.substr(0, hash);
    tag = spec.substr(hash + 1);
    return !bot.empty() && isHex6(tag) && !question.empty();
}

int main() {
    std::string line; int n = 0, bad = 0;
    while (std::getline(std::cin, line)) {
        if (line.rfind("WIRE	", 0) != 0) continue;
        std::istringstream is(line.substr(5));
        std::string kind, chan, msg;
        std::getline(is, kind, '	'); std::getline(is, chan, '	'); std::getline(is, msg);
        ++n;
        const std::string log = "12/28 19:30:00.000  |Hchannel:channel:5|h[5. " + chan + "]|h |Hplayer:Tester-TestRealm|h[Tester]|h: " + msg;
        bool ok = kind == "CHANNEL" && isChan(chan);
        hv::GameQuestion q; hv::GameControl c;
        std::string bot, tag, question; bool hasRect = false;
        if (hv::parseChatLogControl(log, "Tester", c)) {
            ok = ok && !hv::parseChatLogQuestion(log, "Tester", q) && c.channel == chan;
            if (msg.rfind("[HV:panel=open", 0) == 0 || msg.rfind("[HV:dock=on", 0) == 0) ok = ok && c.dockRect.valid;
        } else if (hv::parseChatLogQuestion(log, "Tester", q) && matchQuestion(msg, bot, tag, hasRect, question)) {
            ok = ok && q.bot == bot && q.tag == tag && q.question == question && q.channel == chan &&
                 q.dockRect.valid == hasRect;
        } else ok = false;
        std::cout << (ok ? "[ok]   " : "[fail] ") << "wire: " << msg << "\n";
        bad += !ok;
    }
    std::cout << (n - bad) << "/" << n << " wire-format checks passed\n";
    return (n > 0 && bad == 0) ? 0 : 1;
}
