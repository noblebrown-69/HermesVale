#include "monitor.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <sstream>

namespace hv {
namespace {

constexpr std::size_t kLimit = 2000;
const char* const kDot = " \xC2\xB7 ";

void mlog(const std::string& s) { std::cout << ("monitor: " + s + "\n") << std::flush; }

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string trim(const std::string& s, const char* chars = " \t\r\n") {
    const auto a = s.find_first_not_of(chars);
    return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(chars) - a + 1);
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string oneLine(std::string s) {
    for (char& c : s) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return trim(s);
}

bool cont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// Byte offset at or before n that does not split a UTF-8 sequence.
std::size_t boundary(const std::string& s, std::size_t n) {
    if (n >= s.size()) return s.size();
    while (n > 0 && cont(s[n])) --n;
    return n;
}

std::string clip(const std::string& s, std::size_t n) {
    return s.size() <= n ? s : s.substr(0, boundary(s, n - 3)) + "...";
}

bool newer(const std::string& a, const std::string& b) { return a.size() != b.size() ? a.size() > b.size() : a > b; }

bool hasTag(const std::string& text, const std::string& tag) { return upper(text).find("[HV#" + upper(tag) + "]") != std::string::npos; }

long long retryMs(const HttpResponse& r, int fallback) {
    const double s = parseRetryAfterSeconds(r.body);
    return s > 0 ? static_cast<long long>(std::ceil(std::min(s, 3600.0) * 1000.0)) + 50 : fallback;
}

}  // namespace

const char* verdictName(Verdict v) {
    switch (v) {
        case Verdict::Ok: return "OK";
        case Verdict::Minor: return "MINOR";
        case Verdict::Wrong: return "WRONG";
        default: return "";
    }
}

std::vector<std::string> formatExchange(const std::string& reviewerId, const std::string& tag, const Exchange& x, const std::string& tools) {
    char lat[32];
    std::snprintf(lat, sizeof lat, "%.1fs", x.latencyMs / 1000.0);
    std::string rest = "<@" + reviewerId + "> [HV#" + tag + "] " + clip(oneLine(x.botName), 60) + kDot + x.kind + kDot +
                       clip(oneLine(x.character), 160) + kDot + lat + kDot + "tools: " + clip(oneLine(tools), 200) +
                       "\n**Q:** " + trim(x.question) + "\n**A:** " + trim(x.answer);
    // Limits are in bytes, which never undercounts Discord's characters.
    std::vector<std::string> parts;
    std::string prefix;
    while (prefix.size() + rest.size() > kLimit) {
        const std::size_t room = kLimit - prefix.size();
        std::size_t cut = rest.rfind('\n', room);
        if (cut == std::string::npos || cut < room / 2) cut = rest.rfind(' ', room);
        if (cut == std::string::npos || cut < room / 2) cut = boundary(rest, room);
        parts.push_back(prefix + trim(rest.substr(0, cut)));
        rest = trim(rest.substr(cut));
        prefix = "[HV#" + tag + " cont]\n";
    }
    if (!rest.empty()) parts.push_back(prefix + rest);
    return parts;
}

std::string formatMonitorContext(const std::string& tag, const std::string& context) {
    const std::string c = trim(context);
    return c.empty() ? c : clip("[HV#" + tag + " ctx]\n" + c, kLimit);
}

bool parseReview(const std::string& text, Review& out) {
    out.verdict = Verdict::None;
    out.correction.clear();
    out.note.clear();
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const std::string l = trim(line);
        if (l.empty() || l.rfind("\x60\x60\x60", 0) == 0) continue;
        // Tolerate a leading mention, tag, bullet or bold markup.
        std::string k = l;
        for (;;) {
            k = trim(k, " \t*_>-\x60");
            const char close = k.rfind("<@", 0) == 0 ? '>' : upper(k.substr(0, 4)) == "[HV#" ? ']' : 0;
            const auto e = close ? k.find(close) : std::string::npos;
            if (e == std::string::npos) break;
            k = k.substr(e + 1);
        }
        const std::string u = upper(k);
        auto field = [&](const std::string& key, std::string& v) {
            if (u.rfind(key, 0) != 0) return false;
            std::size_t i = k.find_first_not_of("*_ ", key.size());
            if (i == std::string::npos || k[i] != ':') return false;
            i = k.find_first_not_of("*_ \x60", i + 1);
            v = i == std::string::npos ? std::string() : k.substr(i);
            return true;
        };
        std::string v;
        if (field("VERDICT", v)) {
            const std::string w = upper(v.substr(0, v.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")));
            if (w == "OK") out.verdict = Verdict::Ok;
            else if (w == "MINOR") out.verdict = Verdict::Minor;
            else if (w == "WRONG") out.verdict = Verdict::Wrong;
        } else if (field("CORRECTION", v)) out.correction = v;
        else if (field("NOTE-FOR-JAINA", v) || field("NOTE-FOR-BOT", v)) out.note = v;
        // Any other line (such as the reviewer's own comment) is ignored: each field ends with its line.
    }
    for (std::string* f : {&out.correction, &out.note}) {
        const std::string u = upper(trim(*f, " .*-"));
        if (u.empty() || u == "NONE" || u == "N/A") f->clear();
    }
    out.correction = clip(out.correction, 1000);
    return out.verdict != Verdict::None;
}

void NoteQueue::add(const std::string& note) {
    std::string n = oneLine(note);
    std::size_t chars = 0;
    for (std::size_t i = 0; i < n.size(); ++i)
        if (!cont(n[i]) && chars++ == 300) { n.resize(i); break; }
    if (n.empty() || std::find(notes_.begin(), notes_.end(), n) != notes_.end()) return;
    if (notes_.size() == 3) notes_.pop_front();
    notes_.push_back(n);
}

std::string NoteQueue::take(const std::string& reviewer) {
    std::string s;
    for (const auto& n : notes_) s += "Reviewer note (" + reviewer + "): " + n + "\n";
    notes_.clear();
    return s;
}

Monitor* Monitor::start(const MonitorConfig& cfg, HttpTransport transport) {
    if (!cfg.enabled) return nullptr;
    MonitorConfig c = cfg;
    c.channelId = extractDiscordUserId(c.channelId);
    c.reviewerId = extractDiscordUserId(c.reviewerId);
    if (c.channelId.empty() || c.reviewerId.empty()) { mlog("off: [monitor] needs a numeric channel_id and reviewer_user_id"); return nullptr; }
    std::string token = resolveSecret({}, c.tokenFile);
    if (token.empty()) { mlog("off: no token in [monitor] discord_token_file"); return nullptr; }
    if (c.reviewerName.empty()) c.reviewerName = "Reviewer";
    mlog("enabled (reviewer " + c.reviewerName + ", channel " + c.channelId + ")");
    return new Monitor(c, std::move(token), transport ? std::move(transport) : HttpTransport(httpRequest));
}

Monitor::Monitor(const MonitorConfig& cfg, std::string token, HttpTransport t)
    : cfg_(cfg), token_(std::move(token)), transport_(std::move(t)), thread_([this] { run(); }) {}

Monitor::~Monitor() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
        if (!queue_.empty()) mlog("failed: " + std::to_string(queue_.size()) + " queued post(s) unsent at shutdown");
    }
    cv_.notify_all();
    thread_.join();
}

void Monitor::post(Exchange x) {
    { std::lock_guard<std::mutex> lk(mu_); queue_.push_back({std::move(x), {}}); }
    cv_.notify_all();
}

void Monitor::notice(const std::string& text) {
    { std::lock_guard<std::mutex> lk(mu_); queue_.push_back({Exchange{}, text}); }
    cv_.notify_all();
}

std::string Monitor::takeNotes(const std::string& botId) {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = notes_.find(botId);
    if (it == notes_.end()) return {};
    std::string s = it->second.take(cfg_.reviewerName);
    notes_.erase(it);
    if (!s.empty()) mlog("injecting into next question: " + oneLine(s));
    return s;
}

void Monitor::collect(std::vector<Review>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (done_.empty()) return;
    out.insert(out.end(), done_.begin(), done_.end());
    done_.clear();
}

bool Monitor::sleepMs(long long ms) {
    std::unique_lock<std::mutex> lk(mu_);
    return !cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return stop_; });
}

HttpResponse Monitor::call(const std::string& method, const std::string& query, const std::string& body) {
    HttpRequest r;
    r.method = method;
    r.url = cfg_.apiBase + "/channels/" + cfg_.channelId + "/messages" + query;
    r.body = body;
    r.timeoutSeconds = 10;
    r.headers = {{"Authorization", "Bot " + token_}, {"Accept", "application/json"}};
    if (method == "POST") r.headers.push_back({"Content-Type", "application/json"});
    return transport_(r);
}

// Rate limits are waited out; network and server errors back off for a while.
std::string Monitor::send(const std::string& content, bool mention, const std::string& what) {
    const std::string body = "{\"content\":\"" + discordJsonEscape(content) + "\",\"nonce\":\"" + generateRequestTag() +
                             generateRequestTag() + "\",\"enforce_nonce\":true,\"allowed_mentions\":{\"parse\":[]" +
                             (mention ? ",\"users\":[\"" + cfg_.reviewerId + "\"]" : std::string()) + "}}";
    int failures = 0;
    for (;;) {
        const HttpResponse r = call("POST", "", body);
        long long wait;
        if (r.ok && r.status >= 200 && r.status < 300) {
            const std::string id = parseDiscordMessageId(r.body);
            mlog(id.empty() ? "failed: " + what + ": no message id returned" : "posted " + what + " id=" + id);
            return id;
        }
        if (r.ok && r.status == 429) {
            wait = retryMs(r, cfg_.backoffMs * 5);
            mlog("rate limited; " + what + " stays queued for " + std::to_string(wait) + " ms");
        } else if ((!r.ok || r.status >= 500) && failures < 8) {
            wait = std::min<long long>(60000, static_cast<long long>(cfg_.backoffMs) << failures++);
            mlog(what + ": " + discordError(r) + "; retrying in " + std::to_string(wait) + " ms");
        } else {
            mlog("failed: " + what + " not posted: " + discordError(r));
            return {};
        }
        if (!sleepMs(wait)) { mlog("failed: " + what + " unsent at shutdown"); return {}; }
    }
}

void Monitor::deliver(const Exchange& x) {
    std::string tools = "unknown";
    if (!x.toolsRequest.url.empty()) {
        const HttpResponse r = transport_(x.toolsRequest);
        if (r.ok && r.status == 200) tools = parseSessionTools(r.body, x.from, x.to);
    }
    std::string tag;
    do tag = generateRequestTag();
    while (std::any_of(pending_.begin(), pending_.end(), [&](const Pending& p) { return p.tag == tag; }));
    const auto parts = formatExchange(cfg_.reviewerId, tag, x, tools);
    const std::string name = "[HV#" + tag + "]";
    Pending p{tag, x.botId, x.requestId, {}, 0};
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const std::string id = send(parts[i], i == 0, i ? name + " part " + std::to_string(i + 1) : name + " " + x.kind);
        if (id.empty()) break;
        p.ids.push_back(id);
    }
    if (p.ids.empty()) return;
    if (cfg_.includeContext) {
        const std::string c = formatMonitorContext(tag, x.context);
        if (!c.empty()) {
            const std::string id = send(c, false, name + " context");
            if (!id.empty()) p.ids.push_back(id);
        }
    }
    if (pending_.empty()) cursor_ = p.ids.front();
    p.until = nowMs() + cfg_.waitMs;
    pending_.push_back(std::move(p));
}

void Monitor::poll() {
    const long long now = nowMs();
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (now < it->until) { ++it; continue; }
        mlog("[HV#" + it->tag + "] expired without a review");
        it = pending_.erase(it);
    }
    if (pending_.empty()) return;
    const HttpResponse r = call("GET", "?after=" + cursor_ + "&limit=50", "");
    if (r.ok && r.status == 429) { sleepMs(retryMs(r, cfg_.pollMs)); return; }
    if (!r.ok || r.status < 200 || r.status >= 300) {
        if (!pollFailed_) mlog("poll failed: " + discordError(r));
        pollFailed_ = true;
        return;
    }
    pollFailed_ = false;
    auto msgs = parseDiscordMessages(r.body);
    std::sort(msgs.begin(), msgs.end(), [](const DiscordMessage& a, const DiscordMessage& b) { return newer(b.id, a.id); });
    for (const auto& m : msgs) {
        if (newer(m.id, cursor_)) cursor_ = m.id;
        if (m.authorId != cfg_.reviewerId) continue;
        auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& p) {
            return !m.referencedMessageId.empty() && std::find(p.ids.begin(), p.ids.end(), m.referencedMessageId) != p.ids.end();
        });
        if (it == pending_.end())
            it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& p) { return hasTag(m.content, p.tag); });
        if (it == pending_.end()) continue;
        Review v;
        if (!parseReview(stripReplyTag(m.content, it->tag), v)) {
            mlog("[HV#" + it->tag + "] reply " + m.id + " has no valid VERDICT; still waiting: " + clip(oneLine(m.content), 200));
            continue;
        }
        v.requestId = it->requestId;
        v.tag = it->tag;
        v.replyId = m.id;
        mlog("[HV#" + v.tag + "] review " + m.id + " verdict=" + verdictName(v.verdict) +
            (v.correction.empty() ? "" : " correction=\"" + v.correction + "\"") +
            (v.note.empty() ? "" : " note=\"" + v.note + "\"" + (cfg_.injectNotes ? "" : " (injection off)")));
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (cfg_.injectNotes && !v.note.empty()) notes_[it->botId].add(v.note);
            done_.push_back(std::move(v));
        }
        pending_.erase(it);
    }
}

void Monitor::run() {
    long long next = 0;
    for (;;) {
        Item item;
        bool have = false;
        {
            std::unique_lock<std::mutex> lk(mu_);
            auto ready = [&] { return stop_ || !queue_.empty(); };
            if (pending_.empty()) cv_.wait(lk, ready);
            else cv_.wait_for(lk, std::chrono::milliseconds(std::max(0LL, next - nowMs())), ready);
            if (stop_) return;
            if (!queue_.empty()) { item = std::move(queue_.front()); queue_.pop_front(); have = true; }
        }
        if (have) {
            const bool idle = pending_.empty();
            if (!item.notice.empty()) send(item.notice, false, "notice \"" + item.notice + "\"");
            else deliver(item.x);
            if (idle) next = nowMs() + cfg_.pollMs;
        }
        if (!pending_.empty() && nowMs() >= next) {
            poll();
            next = nowMs() + cfg_.pollMs;
        }
    }
}

void monitorSelfTest(const std::function<void(bool, const std::string&)>& check) {
    auto has = [](const std::string& s, const std::string& n) { return s.find(n) != std::string::npos; };
    const std::string tag = generateRequestTag();
    check(tag.size() == 6 && tag.find_first_not_of("0123456789abcdef") == std::string::npos, "monitor: tag is 6 hex characters");

    Exchange x;
    x.requestId = 7; x.botId = "b"; x.botName = "Guide"; x.character = "Aldric (Human Warrior, Alliance, L19, Westfall)";
    x.question = "Where now?"; x.answer = "Go east."; x.context = "Zone: Westfall"; x.latencyMs = 2340;
    auto parts = formatExchange("42", "a1b2c3", x, "none");
    check(parts.size() == 1 && parts[0] == std::string("<@42> [HV#a1b2c3] Guide") + kDot + "answer" + kDot + x.character + kDot + "2.3s" + kDot +
          "tools: none\n**Q:** Where now?\n**A:** Go east.", "monitor: exchange format");
    Exchange big = x;
    big.answer.clear();
    for (int i = 0; i < 700; ++i) big.answer += "word" + std::to_string(i) + " ";
    parts = formatExchange("42", "a1b2c3", big, "none");
    bool fits = parts.size() >= 3 && has(parts.back(), "word699");
    for (std::size_t i = 0; i < parts.size(); ++i)
        fits = fits && parts[i].size() <= 2000 && has(parts[i], "<@42>") == (i == 0) && (i == 0 || parts[i].rfind("[HV#a1b2c3 cont]\nword", 0) == 0);
    check(fits, "monitor: long exchanges split on word boundaries, one mention");
    big.answer.clear();
    for (int i = 0; i < 1500; ++i) big.answer += "\xE2\x80\x94";
    parts = formatExchange("42", "a1b2c3", big, "none");
    check(parts.size() > 1 && parts[1].size() <= 2000 && !cont(parts[1][17]), "monitor: splits keep UTF-8 intact");
    const std::string c = formatMonitorContext("a1b2c3", std::string(5000, 'c'));
    check(c.size() == 2000 && c.rfind("[HV#a1b2c3 ctx]\n", 0) == 0 && formatMonitorContext("a1b2c3", " \n").empty(), "monitor: context message is tagged and truncated");

    Review v;
    check(parseReview("[HV#a1b2c3] VERDICT: WRONG\nCORRECTION: Go west.\nNOTE-FOR-JAINA: Check directions.", v) &&
          v.verdict == Verdict::Wrong && v.correction == "Go west." && v.note == "Check directions.", "monitor: reply with all three fields");
    check(parseReview("**VERDICT:** minor", v) && v.verdict == Verdict::Minor && v.correction.empty() && v.note.empty(), "monitor: optional fields may be missing");
    check(parseReview("verdict: ok\nNOTE-FOR-BOT: none", v) && v.verdict == Verdict::Ok && v.note.empty(), "monitor: NOTE-FOR-BOT alias, 'none' ignored");
    check(!parseReview("CORRECTION: Go west.", v) && !parseReview("VERDICT: MAYBE", v), "monitor: a valid VERDICT is required");
    // Illidan's reply shape: three fields, then a two-line in-character comment.
    check(parseReview("[HV#6d81a9] VERDICT: MINOR\nCORRECTION: Old Ironforge is not Redridge.\nNOTE-FOR-JAINA: Check where a quest takes place.\n"
                      "Redridge, yes.\nBut do not haul an Ironforge grudge to the wrong mountains, champion.", v) &&
          v.verdict == Verdict::Minor && v.correction == "Old Ironforge is not Redridge." && v.note == "Check where a quest takes place.",
          "monitor: a two-line comment after the fields stays out of the correction and the note");
    check(parseReview("VERDICT: WRONG\nCORRECTION: Go west.\nComment between the fields.\nNOTE-FOR-BOT: Check the map.\nAnother comment.", v) &&
          v.correction == "Go west." && v.note == "Check the map.", "monitor: each field ends at the end of its line");
    {
        NoteQueue only;
        only.add(v.note);
        check(only.take("Illidan") == "Reviewer note (Illidan): Check the map.\n", "monitor: injected text is the NOTE-FOR-JAINA/NOTE-FOR-BOT line only");
    }

    NoteQueue q;
    for (const char* n : {"one", "two", "three"}) q.add(n);
    q.add(std::string(400, 'z'));
    const std::size_t held = q.size();
    const std::string notes = q.take("Sage");
    check(held == 3 && !has(notes, "one") && notes.rfind("Reviewer note (Sage): two\n", 0) == 0 && has(notes, std::string(300, 'z') + "\n") &&
          !has(notes, std::string(301, 'z')) && q.take("Sage").empty(), "monitor: notes capped at 3 x 300 characters and used once");

    const std::string tr = R"({"data":[{"id":1,"role":"user","timestamp":10},{"id":2,"role":"assistant","timestamp":11,"tool_calls":[{"function":{"name":"old"}}]},
{"id":3,"role":"user","timestamp":20.1},{"id":4,"role":"assistant","timestamp":21,"tool_calls":[{"function":{"name":"terminal","arguments":"{\"command\":\"bash x/scripts/kb_search.sh a\"}"}},{"function":{"name":"memory"}},{"function":{"name":"memory"}}]},
{"id":5,"role":"user","timestamp":30}]})";
    check(parseSessionTools(tr, 20, 25) == "terminal(kb_search.sh), memory x2" && parseSessionTools(tr, 29, 31) == "none" &&
          parseSessionTools(tr, 40, 50) == "unknown" && parseSessionTools("nope", 0, 1) == "unknown", "monitor: tool list for this turn only");

    // Mock Discord behind the injected transport.
    std::error_code ec;
    const std::string tokFile = (std::filesystem::temp_directory_path(ec) / ("hv-monitor-selftest-" + tag + ".tmp")).string();
    if (std::FILE* f = std::fopen(tokFile.c_str(), "w")) { std::fputs("mock\n", f); std::fclose(f); }
    MonitorConfig cfg;
    check(Monitor::start(cfg) == nullptr, "monitor: off by default");
    cfg.enabled = true; cfg.tokenFile = tokFile; cfg.channelId = "100"; cfg.reviewerId = "42"; cfg.reviewerName = "Sage";
    cfg.apiBase = "mock"; cfg.pollMs = 10; cfg.waitMs = 1000; cfg.backoffMs = 5;
    std::mutex mu;
    std::vector<std::string> posts, polls;
    int limited = 0, mode = 0;
    auto msg = [](int id, const char* who, const std::string& ref, const std::string& text) {
        return "{\"id\":\"" + std::to_string(id) + "\",\"author\":{\"id\":\"" + who + "\"},\"content\":\"" + discordJsonEscape(text) + "\"" +
               (ref.empty() ? "" : ",\"message_reference\":{\"message_id\":\"" + ref + "\"}") + "}";
    };
    HttpTransport mock = [&](const HttpRequest& r) {
        std::lock_guard<std::mutex> lk(mu);
        HttpResponse res; res.ok = true; res.status = 200;
        if (r.url == "tools") { res.body = tr; return res; }
        if (r.method == "POST") {
            if (limited++ == 0) { res.status = 429; res.body = "{\"retry_after\":0.01}"; return res; }
            posts.push_back(r.body);
            res.body = "{\"id\":\"" + std::to_string(1000 + posts.size() * 10) + "\"}";
            return res;
        }
        polls.push_back(r.url);
        res.body = "[]";
        if (mode == 0 && polls.size() == 1) res.body = "[" + msg(1101, "42", "1010", "Looking.") + "," + msg(1100, "99", "1010", "VERDICT: WRONG") + "]";
        else if (mode == 0 && polls.size() == 2) res.body = "[" + msg(1102, "42", "1010", "VERDICT: MINOR\nCORRECTION: Go west.\nNOTE-FOR-BOT: Check directions.") + "]";
        else if (mode == 1 && posts.size() >= 5) {
            const auto at = posts[3].find("[HV#");
            res.body = "[" + msg(1200, "42", "", posts[3].substr(at, 11) + " VERDICT: OK") + "]";
        }
        return res;
    };
    auto nap = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    auto await = [&](Monitor& m) { std::vector<Review> got; for (int i = 0; i < 300 && got.empty(); ++i) { nap(10); m.collect(got); } return got; };
    auto count = [&](const std::vector<std::string>& l) { std::lock_guard<std::mutex> lk(mu); return l.size(); };
    Monitor* m = Monitor::start(cfg, mock);
    check(m != nullptr, "monitor: starts with a complete config");
    if (m) {
        nap(50);
        check(count(polls) == 0, "monitor: no polling while idle");
        x.toolsRequest.url = "tools"; x.from = 20; x.to = 25;
        m->post(x);
        auto got = await(*m);
        check(got.size() == 1 && got[0].requestId == 7 && got[0].verdict == Verdict::Minor && got[0].replyId == "1102",
              "monitor: mock reply matched by reference; wrong author and missing verdict ignored");
        {
            std::lock_guard<std::mutex> lk(mu);
            check(posts.size() == 2 && has(posts[0], "\"parse\":[],\"users\":[\"42\"]") && has(posts[0], "memory x2") &&
                  has(posts[1], " ctx]") && !has(posts[1], "users") && !has(posts[1], "<@"), "monitor: 429 retried, only the reviewer is pinged");
            check(polls.size() == 2 && has(polls[0], "after=1010") && has(polls[1], "after=1101"), "monitor: polling advances the after= cursor");
        }
        check(m->takeNotes("other").empty() && m->takeNotes("b") == "Reviewer note (Sage): Check directions.\n" && m->takeNotes("b").empty(), "monitor: note reaches that bot once");
        nap(60);
        check(count(polls) == 2, "monitor: polling stops once reviewed");
        { std::lock_guard<std::mutex> lk(mu); mode = 1; }
        m->notice("Guide session started");
        m->post(x);
        got = await(*m);
        check(got.size() == 1 && got[0].verdict == Verdict::Ok, "monitor: mock reply matched by tag");
        { std::lock_guard<std::mutex> lk(mu); mode = 2; check(posts.size() == 5 && !has(posts[2], "users"), "monitor: notices ping nobody"); }
        m->post(x);
        nap(1500);
        const std::size_t n = count(polls);
        nap(80);
        check(count(polls) == n, "monitor: polling stops after a tag expires");
        delete m;
    }
    std::remove(tokFile.c_str());
}

}  // namespace hv
