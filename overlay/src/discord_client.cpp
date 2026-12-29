#include "discord_client.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <thread>

namespace hv {
namespace {

std::string trim(const std::string& s) {
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string envOrEmpty(const char* name) {
    if (!name || !*name) return {};
#if defined(_WIN32)
    char* val = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&val, &len, name) != 0 || !val) return {};
    std::string out(val);
    std::free(val);
    return trim(out);
#else
    const char* v = std::getenv(name);
    return v ? trim(std::string(v)) : std::string();
#endif
}

std::string stripQuotes(std::string s) {
    s = trim(s);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                          (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

std::string jsonEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\b': o += "\\b"; break;
            case '\f': o += "\\f"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    o += buf;
                } else {
                    o.push_back(static_cast<char>(c));
                }
        }
    }
    return o;
}

// ---- Minimal self-contained JSON parser ------------------------------------

struct JsonVal {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<JsonVal> arr;
    std::map<std::string, JsonVal> obj;

    const JsonVal* get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
    std::string strField(const std::string& key) const {
        const JsonVal* v = get(key);
        return (v && v->type == Type::String) ? v->str : std::string();
    }
    bool boolField(const std::string& key) const {
        const JsonVal* v = get(key);
        return (v && v->type == Type::Bool) ? v->b : false;
    }
};

void appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

struct JsonParser {
    const std::string& s;
    std::size_t i = 0;

    void ws() {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    }

    bool parseHex4(std::uint32_t& out) {
        if (i + 4 > s.size()) return false;
        std::uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[i + k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return false;
        }
        i += 4;
        out = v;
        return true;
    }

    bool parseString(std::string& out) {
        ws();
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        out.clear();
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') return true;
            if (c == '\\' && i < s.size()) {
                char e = s[i++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        std::uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF && i + 2 <= s.size() &&
                            s[i] == '\\' && s[i + 1] == 'u') {
                            std::size_t save = i;
                            i += 2;
                            std::uint32_t low = 0;
                            if (parseHex4(low) && low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                            } else {
                                i = save;
                            }
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseValue(JsonVal& v, int depth = 0) {
        if (depth > 32) return false;
        ws();
        if (i >= s.size()) return false;
        char c = s[i];
        if (c == '"') {
            v.type = JsonVal::Type::String;
            return parseString(v.str);
        }
        if (c == '{') {
            v.type = JsonVal::Type::Object;
            ++i;
            ws();
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            while (i < s.size()) {
                std::string key;
                if (!parseString(key)) return false;
                ws();
                if (i >= s.size() || s[i] != ':') return false;
                ++i;
                JsonVal child;
                if (!parseValue(child, depth + 1)) return false;
                v.obj[std::move(key)] = std::move(child);
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return false;
            }
            return false;
        }
        if (c == '[') {
            v.type = JsonVal::Type::Array;
            ++i;
            ws();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (i < s.size()) {
                JsonVal elem;
                if (!parseValue(elem, depth + 1)) return false;
                v.arr.push_back(std::move(elem));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return false;
            }
            return false;
        }
        if (s.compare(i, 4, "true") == 0) {
            v.type = JsonVal::Type::Bool; v.b = true; i += 4; return true;
        }
        if (s.compare(i, 5, "false") == 0) {
            v.type = JsonVal::Type::Bool; v.b = false; i += 5; return true;
        }
        if (s.compare(i, 4, "null") == 0) {
            v.type = JsonVal::Type::Null; i += 4; return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            std::size_t start = i;
            if (s[i] == '-') ++i;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
            if (i < s.size() && s[i] == '.') {
                ++i;
                while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
            }
            if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
                ++i;
                if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
                while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
            }
            v.type = JsonVal::Type::Number;
            try {
                v.num = std::stod(s.substr(start, i - start));
            } catch (...) {
                v.num = 0.0;
            }
            return true;
        }
        return false;
    }
};

DiscordMessage messageFromJson(const JsonVal& obj) {
    DiscordMessage m;
    m.id = obj.strField("id");
    m.content = obj.strField("content");
    m.webhookId = obj.strField("webhook_id");
    if (const JsonVal* author = obj.get("author")) {
        m.authorId = author->strField("id");
        m.authorName = author->strField("username");
        m.authorBot = author->boolField("bot");
    }
    if (const JsonVal* ref = obj.get("message_reference")) {
        m.referencedMessageId = ref->strField("message_id");
    }
    return m;
}

bool containsTag(const std::string& content, const std::string& tag) {
    if (tag.empty()) return false;
    const std::string needle = "[hv#" + lower(tag) + "]";
    return lower(content).find(needle) != std::string::npos;
}

bool containsDifferentTag(const std::string& content, const std::string& expectedTag) {
    const std::string lc = lower(content);
    const std::string want = "[hv#" + lower(expectedTag) + "]";
    std::size_t pos = 0;
    while ((pos = lc.find("[hv#", pos)) != std::string::npos) {
        const auto close = lc.find(']', pos);
        if (close == std::string::npos) break;
        const std::string found = lc.substr(pos, close - pos + 1);
        if (found != want) return true;
        pos = close + 1;
    }
    return false;
}

std::string buildDiscordError(const HttpResponse& res) {
    JsonParser p{res.body};
    JsonVal root;
    if (p.parseValue(root)) {
        const std::string msg = root.strField("message");
        if (!msg.empty()) return "HTTP " + std::to_string(res.status) + ": " + msg;
    }
    std::string body = trim(res.body);
    if (body.size() > 200) body = body.substr(0, 200) + "...";
    return "HTTP " + std::to_string(res.status) + (body.empty() ? "" : ": " + body);
}

}  // namespace

std::string resolveSecret(const std::string& envName,
                          const std::string& filePath,
                          const std::string& fileKey) {
    if (!envName.empty()) {
        const std::string v = envOrEmpty(envName.c_str());
        if (!v.empty()) return v;
    }
    if (filePath.empty()) return {};

    std::ifstream in(filePath);
    if (!in) return {};

    std::string rawFallback;
    std::string line;
    const std::string wantKey = fileKey.empty() ? std::string("DISCORD_BOT_TOKEN") : fileKey;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        if (t.rfind("export ", 0) == 0) t = trim(t.substr(7));
        const auto eq = t.find('=');
        if (eq == std::string::npos) {
            if (rawFallback.empty()) rawFallback = stripQuotes(t);
            continue;
        }
        const std::string k = trim(t.substr(0, eq));
        const std::string v = stripQuotes(t.substr(eq + 1));
        if (k == wantKey && !v.empty()) return v;
    }
    return rawFallback;
}

std::string extractDiscordUserId(const std::string& raw) {
    std::string s = trim(raw);
    if (s.rfind("<@!", 0) == 0 && s.back() == '>') s = s.substr(3, s.size() - 4);
    else if (s.rfind("<@", 0) == 0 && s.size() > 3 && s[2] != '&' && s.back() == '>')
        s = s.substr(2, s.size() - 3);
    s = trim(s);
    if (s.empty()) return {};
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return {};
    }
    return s;
}

std::string generateRequestTag(std::uint64_t seq) {
    static std::atomic<std::uint64_t> counter{1};
    std::uint64_t n = seq ? seq : counter.fetch_add(1, std::memory_order_relaxed);
    std::random_device rd;
    const std::uint32_t mix = (static_cast<std::uint32_t>(rd()) ^
                               static_cast<std::uint32_t>(n * 2654435761u)) &
                              0xFFFFFFu;
    char buf[16];
    std::snprintf(buf, sizeof buf, "%06x", mix);
    return std::string(buf);
}

std::string formatDiscordQuestion(const std::string& mention,
                                  const std::string& tag,
                                  const std::string& question,
                                  const std::string& contextBlock,
                                  std::size_t maxLen) {
    if (maxLen < 64) maxLen = 64;
    const std::string tagStr = "[HV#" + tag + "]";
    std::string header;
    if (!mention.empty()) header += mention + " ";
    header += tagStr + " " + trim(question);

    const std::string footer =
        "\nReply concisely for an in-game HUD; reply to this message or include " + tagStr + ".";

    if (header.size() >= maxLen) {
        return header.substr(0, maxLen - 3) + "...";
    }

    const std::string ctx = trim(contextBlock);
    if (ctx.empty()) {
        if (header.size() + footer.size() <= maxLen) return header + footer;
        return header;
    }

    const std::string sep = "\n---\n";
    if (header.size() + sep.size() + ctx.size() + footer.size() <= maxLen) {
        return header + sep + ctx + footer;
    }

    const std::size_t overhead = header.size() + sep.size() + footer.size() + 3;
    if (overhead < maxLen) {
        const std::size_t budget = maxLen - overhead;
        return header + sep + ctx.substr(0, budget) + "..." + footer;
    }
    if (header.size() + footer.size() <= maxLen) return header + footer;
    return header;
}

std::vector<DiscordMessage> parseDiscordMessages(const std::string& jsonBody) {
    std::vector<DiscordMessage> out;
    JsonParser p{jsonBody};
    JsonVal root;
    if (!p.parseValue(root)) return out;
    if (root.type == JsonVal::Type::Array) {
        for (const auto& elem : root.arr) {
            if (elem.type == JsonVal::Type::Object) out.push_back(messageFromJson(elem));
        }
    } else if (root.type == JsonVal::Type::Object) {
        out.push_back(messageFromJson(root));
    }
    return out;
}

std::string parseDiscordMessageId(const std::string& jsonBody) {
    JsonParser p{jsonBody};
    JsonVal root;
    if (!p.parseValue(root) || root.type != JsonVal::Type::Object) return {};
    return root.strField("id");
}

double parseRetryAfterSeconds(const std::string& jsonBody) {
    JsonParser p{jsonBody};
    JsonVal root;
    if (!p.parseValue(root) || root.type != JsonVal::Type::Object) return 0.0;
    const JsonVal* v = root.get("retry_after");
    if (!v || v->type != JsonVal::Type::Number || v->num <= 0.0) return 0.0;
    return v->num;
}

std::string stripReplyTag(const std::string& text, const std::string& tag) {
    std::string out = text;
    if (!tag.empty()) {
        const std::string needle = "[hv#" + lower(tag) + "]";
        for (;;) {
            const std::string lc = lower(out);
            const auto pos = lc.find(needle);
            if (pos == std::string::npos) break;
            out.erase(pos, needle.size());
        }
    }
    return trim(out);
}

DiscordReplyMatch matchDiscordReply(const std::vector<DiscordMessage>& messages,
                                    const std::string& targetBotUserId,
                                    const std::string& postedMessageId,
                                    const std::string& tag) {
    DiscordReplyMatch result;
    if (targetBotUserId.empty()) return result;

    auto scan = [&](bool strictOnly) -> bool {
        for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
            const DiscordMessage& m = *it;
            if (m.authorId != targetBotUserId) continue;
            if (!postedMessageId.empty() && m.id == postedMessageId) continue;
            const std::string cleaned = stripReplyTag(m.content, tag);
            if (cleaned.empty()) continue;

            const bool refsOurs = !postedMessageId.empty() &&
                                  m.referencedMessageId == postedMessageId;
            const bool refsOther = !m.referencedMessageId.empty() &&
                                   m.referencedMessageId != postedMessageId;
            const bool hasOurTag = containsTag(m.content, tag);
            const bool hasOtherTag = containsDifferentTag(m.content, tag);

            if (refsOther || hasOtherTag) continue;
            if (strictOnly) {
                if (refsOurs || hasOurTag) {
                    result.matched = true;
                    result.messageId = m.id;
                    result.text = cleaned;
                    return true;
                }
            } else if (lower(cleaned).find("verdict:") == std::string::npos) {   // live-reviewer replies are not answers
                result.matched = true;
                result.messageId = m.id;
                result.text = cleaned;
                return true;
            }
        }
        return false;
    };

    if (scan(true)) return result;
    scan(false);
    return result;
}

std::string discordJsonEscape(const std::string& s) { return jsonEscape(s); }
std::string discordError(const HttpResponse& res) { return res.ok ? buildDiscordError(res) : res.error; }

std::string parseSessionTools(const std::string& jsonBody, double from, double to) {
    JsonParser p{jsonBody};
    JsonVal root;
    if (!p.parseValue(root)) return "unknown";
    const JsonVal* data = root.get("data");
    if (!data || data->type != JsonVal::Type::Array) return "unknown";
    auto num = [](const JsonVal& v, const char* k) { const JsonVal* n = v.get(k); return n && n->type == JsonVal::Type::Number ? n->num : 0.0; };
    std::vector<const JsonVal*> rows;
    for (const auto& m : data->arr) {
        const double t = num(m, "timestamp");
        if (t >= from && t <= to) rows.push_back(&m);
    }
    std::stable_sort(rows.begin(), rows.end(), [&](const JsonVal* a, const JsonVal* b) { return num(*a, "id") < num(*b, "id"); });
    bool turn = false;
    std::vector<std::pair<std::string, int>> tools;
    for (const JsonVal* m : rows) {
        if (m->strField("role") == "user") turn = true;
        const JsonVal* calls = m->get("tool_calls");
        if (!turn || !calls) continue;
        JsonVal decoded;
        if (calls->type == JsonVal::Type::String) {
            JsonParser q{calls->str};
            if (!q.parseValue(decoded)) continue;
            calls = &decoded;
        }
        for (const auto& c : calls->arr) {
            const JsonVal* fn = c.get("function");
            std::string name = fn ? fn->strField("name") : std::string();
            if (name.empty()) continue;
            if (name == "terminal") {   // name the script a shell call ran
                const std::string args = fn->strField("arguments");
                const auto dir = args.find("scripts/");
                if (dir != std::string::npos) {
                    const auto a = dir + 8, b = args.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-", a);
                    const std::string script = args.substr(a, b == std::string::npos ? b : b - a);
                    if (!script.empty()) name += "(" + script + ")";
                }
            }
            auto it = std::find_if(tools.begin(), tools.end(), [&](const auto& t) { return t.first == name; });
            if (it == tools.end()) tools.push_back({name, 1}); else ++it->second;
        }
    }
    if (!turn) return "unknown";
    std::string list;
    for (const auto& [n, k] : tools) list += (list.empty() ? "" : ", ") + n + (k > 1 ? " x" + std::to_string(k) : "");
    return list.empty() ? "none" : list;
}

DiscordAskResult askDiscordBot(
    const DiscordConfig& cfg,
    const std::string& channelId,
    const std::string& targetBotUserId,
    const std::string& mention,
    const std::string& botName,
    const std::string& question,
    const std::string& contextBlock,
    int timeoutSeconds,
    const std::string& explicitTag,
    HttpTransport transport,
    std::function<void(int)> sleepMsFn) {
    DiscordAskResult out;
    const auto t0 = std::chrono::steady_clock::now();
    auto finish = [&]() -> DiscordAskResult {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        out.elapsedMs = static_cast<int>(ms);
        return out;
    };

    const std::string ch = channelId.empty() ? cfg.channelId : channelId;
    if (ch.empty()) {
        out.text = botName + " has no Discord channel_id configured (set [discord] channel_id in config.ini).";
        return finish();
    }
    const std::string targetId = extractDiscordUserId(targetBotUserId.empty() ? mention : targetBotUserId);
    if (targetId.empty()) {
        out.text = botName + " has no valid discord_user_id in config.ini.";
        return finish();
    }

    const std::string botToken = resolveSecret(cfg.botTokenEnv, cfg.botTokenFile, cfg.botTokenFileKey);
    const std::string webhookUrl = resolveSecret(cfg.webhookUrlEnv, cfg.webhookUrlFile, "DISCORD_WEBHOOK_URL");
    if (botToken.empty()) {
        out.text = "Discord bot token not found. Set " +
                   (cfg.botTokenEnv.empty() ? std::string("bot_token_env or bot_token_file") : cfg.botTokenEnv) +
                   " in [discord] (needed to read replies from the channel).";
        return finish();
    }

    if (!transport) transport = httpRequest;
    if (!sleepMsFn) {
        sleepMsFn = [](int ms) {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        };
    }

    const std::string tag = explicitTag.empty() ? generateRequestTag() : explicitTag;
    out.tag = tag;
    const std::string actualMention = mention.empty() ? ("<@" + targetId + ">") : mention;
    const std::string content = formatDiscordQuestion(actualMention, tag, question, contextBlock);

    HttpRequest postReq;
    postReq.method = "POST";
    postReq.timeoutSeconds = 20;
    postReq.headers.push_back({"Content-Type", "application/json"});
    postReq.headers.push_back({"Accept", "application/json"});
    postReq.body = "{\"content\":\"" + jsonEscape(content) +
                   "\",\"allowed_mentions\":{\"users\":[\"" + jsonEscape(targetId) + "\"]}}";

    if (!webhookUrl.empty()) {
        postReq.url = webhookUrl + (webhookUrl.find('?') == std::string::npos ? "?wait=true" : "&wait=true");
    } else {
        postReq.url = cfg.apiBase + "/channels/" + ch + "/messages";
        postReq.headers.push_back({"Authorization", "Bot " + botToken});
    }

    const HttpResponse postRes = transport(postReq);
    if (!postRes.ok) {
        out.text = "Could not post to Discord for " + botName + ": " + postRes.error;
        return finish();
    }
    if (postRes.status < 200 || postRes.status >= 300) {
        out.text = "Discord rejected the question for " + botName + " (" + buildDiscordError(postRes) + ").";
        return finish();
    }
    out.postedMessageId = parseDiscordMessageId(postRes.body);
    if (out.postedMessageId.empty()) {
        out.text = "Discord did not return a message ID when posting for " + botName + ".";
        return finish();
    }

    const int limitSec = std::max(1, timeoutSeconds > 0 ? timeoutSeconds : cfg.timeoutSeconds);
    const int pollMs = std::clamp(cfg.pollIntervalMs, 300, 10000);
    const auto deadline = t0 + std::chrono::seconds(limitSec);

    int maxPolls = std::max(2, (limitSec * 1000) / pollMs + 2);
    for (int attempt = 0; attempt < maxPolls; ++attempt) {
        const auto now = std::chrono::steady_clock::now();
        if (attempt > 0 && now >= deadline) break;

        if (attempt > 0) {
            const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            if (remMs <= 0) break;
            sleepMsFn(static_cast<int>(std::min<long long>(pollMs, remMs)));
        }

        HttpRequest pollReq;
        pollReq.method = "GET";
        pollReq.timeoutSeconds = 15;
        pollReq.url = cfg.apiBase + "/channels/" + ch + "/messages?after=" + out.postedMessageId + "&limit=20";
        pollReq.headers.push_back({"Authorization", "Bot " + botToken});
        pollReq.headers.push_back({"Accept", "application/json"});

        const HttpResponse pollRes = transport(pollReq);
        if (!pollRes.ok) continue;

        if (pollRes.status == 429) {
            const double waitSec = parseRetryAfterSeconds(pollRes.body);
            const int waitMs = std::clamp(static_cast<int>(std::ceil(waitSec * 1000.0)) + 100, pollMs, 10000);
            sleepMsFn(waitMs);
            continue;
        }
        if (pollRes.status == 401 || pollRes.status == 403) {
            out.text = "Discord denied reading replies in channel " + ch + " (" + buildDiscordError(pollRes) +
                       "). Check bot permissions (Read Message History).";
            return finish();
        }
        if (pollRes.status < 200 || pollRes.status >= 300) continue;

        const auto messages = parseDiscordMessages(pollRes.body);
        const auto match = matchDiscordReply(messages, targetId, out.postedMessageId, tag);
        if (match.matched) {
            out.ok = true;
            out.replyMessageId = match.messageId;
            out.text = match.text;
            return finish();
        }
    }

    out.timedOut = true;
    out.text = "Timed out after " + std::to_string(limitSec) + "s waiting for " + botName + " in Discord.";
    return finish();
}

}  // namespace hv
