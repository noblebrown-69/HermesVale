#pragma once
// Optional live reviewer: mirrors each finished exchange to a Discord channel
// and brings back the reviewer's verdict, correction and note for the bot.
// One background thread; it sleeps until there is something to post or await.

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "discord_client.hpp"

namespace hv {

struct MonitorConfig {
    bool enabled = false;
    std::string tokenFile, channelId, reviewerId;
    std::string reviewerName = "Reviewer";
    bool includeContext = true, injectNotes = true;
    std::string apiBase = "https://discord.com/api/v10";
    int pollMs = 3000, waitMs = 600000, backoffMs = 1000;   // shortened only by tests
};

struct Exchange {
    std::uint64_t requestId = 0;
    std::string botId, botName, kind = "answer", character;
    std::string question, answer, context;
    int latencyMs = 0;
    HttpRequest toolsRequest;          // empty url = tools unknown
    double from = 0, to = 0;           // epoch seconds bounding the turn
};

enum class Verdict { None, Ok, Minor, Wrong };
const char* verdictName(Verdict v);

struct Review {
    std::uint64_t requestId = 0;
    std::string tag, replyId;
    Verdict verdict = Verdict::None;
    std::string correction, note;
};

// First message carries the mention; later ones are "[HV#tag cont]" parts.
std::vector<std::string> formatExchange(const std::string& reviewerId, const std::string& tag,
                                        const Exchange& x, const std::string& tools);
std::string formatMonitorContext(const std::string& tag, const std::string& context);
// False without a valid VERDICT line.
bool parseReview(const std::string& text, Review& out);

class NoteQueue {
public:
    void add(const std::string& note);                       // keeps the newest 3, 300 chars each
    std::string take(const std::string& reviewer);           // empties the queue
    std::size_t size() const { return notes_.size(); }
private:
    std::deque<std::string> notes_;
};

class Monitor {
public:
    // Returns nullptr when disabled or misconfigured (the reason is logged).
    static Monitor* start(const MonitorConfig& cfg, HttpTransport transport = nullptr);
    ~Monitor();
    Monitor(const Monitor&) = delete;
    Monitor& operator=(const Monitor&) = delete;

    void post(Exchange x);
    void notice(const std::string& text);
    std::string takeNotes(const std::string& botId);
    void collect(std::vector<Review>& out);
    const std::string& reviewerId() const { return cfg_.reviewerId; }
    const std::string& reviewerName() const { return cfg_.reviewerName; }

private:
    Monitor(const MonitorConfig& cfg, std::string token, HttpTransport t);
    struct Item { Exchange x; std::string notice; };
    struct Pending { std::string tag, botId; std::uint64_t requestId; std::vector<std::string> ids; long long until; };
    void run();
    bool sleepMs(long long ms);   // false when stopping
    HttpResponse call(const std::string& method, const std::string& query, const std::string& body);
    std::string send(const std::string& content, bool mention, const std::string& what);
    void deliver(const Exchange& x);
    void poll();

    MonitorConfig cfg_;
    std::string token_;
    HttpTransport transport_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    std::vector<Review> done_;
    std::map<std::string, NoteQueue> notes_;
    bool stop_ = false;
    std::vector<Pending> pending_;   // worker thread only
    std::string cursor_;
    bool pollFailed_ = false;
    std::thread thread_;
};

void monitorSelfTest(const std::function<void(bool, const std::string&)>& check);

}  // namespace hv
