#include "wow_lookup.hpp"

#include "http_client.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace hv {

namespace {

std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Design note: JsonReader is a hand-rolled JSON scanner on purpose, a
// zero-external-header tradeoff. It keeps the single binary lean with zero extra
// dependencies and handles UTF-16 surrogate pairs correctly, at the cost of
// assuming well-formed JSON responses. Swap in nlohmann/json later if stricter
// parsing is ever needed.
class JsonReader {
public:
    explicit JsonReader(const std::string& s) : s_(s) {}

    std::size_t pos() const { return i_; }
    void setPos(std::size_t p) { i_ = std::min(p, s_.size()); }
    bool eof() const { return i_ >= s_.size(); }

    void ws() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }

    char peek() {
        ws();
        return i_ < s_.size() ? s_[i_] : '\0';
    }

    bool consume(char c) {
        ws();
        if (i_ < s_.size() && s_[i_] == c) {
            ++i_;
            return true;
        }
        return false;
    }

    bool parseString(std::string& out) {
        ws();
        if (i_ >= s_.size() || s_[i_] != '"') return false;
        ++i_;
        out.clear();
        while (i_ < s_.size()) {
            char c = s_[i_++];
            if (c == '"') return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i_ >= s_.size()) return false;
            c = s_[i_++];
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case '/': out += '/'; break;
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case 'u': {
                    if (i_ + 4 > s_.size()) return false;
                    unsigned cp = static_cast<unsigned>(std::strtoul(s_.substr(i_, 4).c_str(), nullptr, 16));
                    i_ += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i_ + 6 <= s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
                        const unsigned lo = static_cast<unsigned>(std::strtoul(s_.substr(i_ + 2, 4).c_str(), nullptr, 16));
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            i_ += 6;
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: out += c; break;
            }
        }
        return false;
    }

    bool parseNumber(long long& out) {
        ws();
        if (i_ >= s_.size()) return false;
        const std::size_t start = i_;
        if (s_[i_] == '-') ++i_;
        bool digits = false;
        while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) {
            digits = true;
            ++i_;
        }
        if (!digits) {
            i_ = start;
            return false;
        }
        if (i_ < s_.size() && s_[i_] == '.') {
            ++i_;
            while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        }
        if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
            ++i_;
            if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
            while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        }
        const std::string tok = s_.substr(start, i_ - start);
        out = static_cast<long long>(std::strtod(tok.c_str(), nullptr));
        return true;
    }

    bool skipValue(int depth = 0) {
        if (depth > 32) return false;
        ws();
        if (i_ >= s_.size()) return false;
        const char c = s_[i_];
        if (c == '"') {
            std::string dummy;
            return parseString(dummy);
        }
        if (c == '{') {
            ++i_;
            if (consume('}')) return true;
            while (!eof()) {
                std::string k;
                if (!parseString(k)) return false;
                if (!consume(':')) return false;
                if (!skipValue(depth + 1)) return false;
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
            return false;
        }
        if (c == '[') {
            ++i_;
            if (consume(']')) return true;
            while (!eof()) {
                if (!skipValue(depth + 1)) return false;
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
            return false;
        }
        while (i_ < s_.size() && s_[i_] != ',' && s_[i_] != '}' && s_[i_] != ']' &&
               !std::isspace(static_cast<unsigned char>(s_[i_]))) {
            ++i_;
        }
        return true;
    }

private:
    const std::string& s_;
    std::size_t i_ = 0;
};

const char* wowheadSlug(int type) {
    switch (type) {
        case 1: return "npc";
        case 2: return "object";
        case 3: return "item";
        case 4: return "item-set";
        case 5: return "quest";
        case 6: return "spell";
        case 7: return "zone";
        case 8: return "faction";
        case 10: return "achievement";
        default: return nullptr;
    }
}

const char* wowheadCategoryFallback(int type) {
    switch (type) {
        case 1: return "NPC";
        case 2: return "Object";
        case 3: return "Item";
        case 4: return "Item Set";
        case 5: return "Quest";
        case 6: return "Spell";
        case 7: return "Zone";
        case 8: return "Faction";
        default: return "Entry";
    }
}

struct CacheEntry {
    WowheadResult result;
    std::chrono::steady_clock::time_point storedAt;
};

std::mutex g_cacheMu;
std::unordered_map<std::string, CacheEntry> g_wowheadCache;
constexpr int kCacheTtlSeconds = 300;

std::string simplifyFallbackQuery(const std::string& q) {
    std::string s = q;
    s = replaceAll(s, "'s", "");
    s = replaceAll(s, "\xE2\x80\x99s", "");
    std::istringstream in(s);
    std::string tok;
    std::string best;
    while (in >> tok) {
        std::string clean;
        for (unsigned char c : tok)
            if (std::isalnum(c) || c == '-') clean += static_cast<char>(c);
        const std::string lc = lower(clean);
        if (clean.size() >= 4 && lc != "wife" && lc != "quest" && lc != "item" &&
            lc != "where" && lc != "drop" && lc != "drops" && lc != "classic") {
            if (clean.size() > best.size()) best = clean;
        }
    }
    return best;
}

}  // namespace

std::string urlEncode(const std::string& s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0x0F];
        }
    }
    return out;
}

std::string stripHtmlAndEntities(const std::string& s) {
    std::string tmp;
    tmp.reserve(s.size());
    bool inTag = false;
    std::string tag;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '<') {
            inTag = true;
            tag.clear();
            continue;
        }
        if (inTag) {
            if (c == '>') {
                inTag = false;
                const std::string lt = lower(tag);
                if (lt.rfind("br", 0) == 0 || lt == "/tr" || lt == "/p" || lt == "/div") {
                    if (!tmp.empty() && tmp.back() != ' ' && tmp.back() != '\n') tmp += ' ';
                }
            } else if (tag.size() < 16) {
                tag += c;
            }
            continue;
        }
        tmp += c;
    }

    tmp = replaceAll(tmp, "&amp;", "&");
    tmp = replaceAll(tmp, "&lt;", "<");
    tmp = replaceAll(tmp, "&gt;", ">");
    tmp = replaceAll(tmp, "&quot;", "\"");
    tmp = replaceAll(tmp, "&#39;", "'");
    tmp = replaceAll(tmp, "&apos;", "'");
    tmp = replaceAll(tmp, "&nbsp;", " ");

    std::string out;
    out.reserve(tmp.size());
    bool prevSpace = false;
    for (unsigned char c : tmp) {
        if (std::isspace(c)) {
            if (!prevSpace && !out.empty()) out += ' ';
            prevSpace = true;
        } else {
            out += static_cast<char>(c);
            prevSpace = false;
        }
    }
    return trim(out);
}

std::vector<WowheadHit> parseWowheadSuggestions(const std::string& json, int maxHits) {
    std::vector<WowheadHit> dbHits;
    std::vector<WowheadHit> otherHits;
    if (maxHits <= 0) return {};

    JsonReader r(json);
    if (!r.consume('{')) return {};
    bool foundResults = false;
    while (!r.eof()) {
        std::string key;
        if (!r.parseString(key)) break;
        if (!r.consume(':')) break;
        if (key == "results") {
            foundResults = true;
            break;
        }
        if (!r.skipValue()) break;
        if (r.consume('}')) break;
        r.consume(',');
    }
    if (!foundResults || !r.consume('[')) return {};

    if (r.consume(']')) return {};
    while (!r.eof()) {
        if (!r.consume('{')) break;
        WowheadHit hit;
        while (!r.eof()) {
            if (r.consume('}')) break;
            std::string k;
            if (!r.parseString(k)) break;
            if (!r.consume(':')) break;
            if (k == "type") {
                long long v = 0;
                if (r.parseNumber(v)) hit.type = static_cast<int>(v);
                else r.skipValue();
            } else if (k == "id") {
                long long v = 0;
                if (r.parseNumber(v)) hit.id = v;
                else r.skipValue();
            } else if (k == "name") {
                if (!r.parseString(hit.name)) r.skipValue();
            } else if (k == "typeName") {
                if (!r.parseString(hit.category)) r.skipValue();
            } else if (k == "pinDescription") {
                std::string desc;
                if (r.parseString(desc)) hit.summary = stripHtmlAndEntities(desc);
                else r.skipValue();
            } else if (k == "pinFooterText") {
                std::string f;
                if (r.parseString(f)) hit.footer = stripHtmlAndEntities(f);
                else r.skipValue();
            } else {
                if (!r.skipValue()) break;
            }
            if (r.consume('}')) break;
            if (!r.consume(',')) break;
        }

        if (!hit.name.empty() && hit.id > 0) {
            if (hit.category.empty()) hit.category = wowheadCategoryFallback(hit.type);
            if (const char* slug = wowheadSlug(hit.type)) {
                hit.url = std::string("https://www.wowhead.com/classic/") + slug + "=" + std::to_string(hit.id);
            } else if (hit.type == 162) {
                hit.url = "https://www.wowhead.com/classic/news/" + std::to_string(hit.id);
            } else {
                hit.url = "https://www.wowhead.com/classic/search?q=" + urlEncode(hit.name);
            }
            if (hit.summary.size() > 180) hit.summary = hit.summary.substr(0, 177) + "...";

            const bool isNews = (hit.type == 162 || lower(hit.category).find("news") != std::string::npos);
            if (!isNews && wowheadSlug(hit.type) != nullptr) dbHits.push_back(std::move(hit));
            else otherHits.push_back(std::move(hit));
        }

        if (r.consume(']')) break;
        if (!r.consume(',')) break;
    }

    auto& chosen = !dbHits.empty() ? dbHits : otherHits;
    if (static_cast<int>(chosen.size()) > maxHits) chosen.resize(static_cast<std::size_t>(maxHits));
    return chosen;
}

std::string parseWowheadTooltip(const std::string& json) {
    JsonReader r(json);
    if (!r.consume('{')) return {};
    std::string tooltip;
    while (!r.eof()) {
        std::string k;
        if (!r.parseString(k)) break;
        if (!r.consume(':')) break;
        if (k == "tooltip") {
            if (r.parseString(tooltip)) break;
        } else {
            if (!r.skipValue()) break;
        }
        if (r.consume('}')) break;
        if (!r.consume(',')) break;
    }
    std::string clean = stripHtmlAndEntities(tooltip);
    if (clean.size() > 220) clean = clean.substr(0, 217) + "...";
    return clean;
}

WowheadResult lookupWowhead(const std::string& query, int maxHits, int timeoutSec) {
    WowheadResult res;
    res.query = trim(query);
    res.effectiveQuery = res.query;
    res.searchUrl = "https://www.wowhead.com/classic/search?q=" + urlEncode(res.query);
    if (res.query.empty()) {
        res.error = "empty query";
        return res;
    }

    const std::string cacheKey = lower(res.query) + "#" + std::to_string(maxHits);
    {
        std::lock_guard<std::mutex> lk(g_cacheMu);
        auto it = g_wowheadCache.find(cacheKey);
        if (it != g_wowheadCache.end()) {
            const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now() - it->second.storedAt)
                                 .count();
            if (age <= kCacheTtlSeconds) {
                WowheadResult cached = it->second.result;
                cached.fromCache = true;
                return cached;
            }
            g_wowheadCache.erase(it);
        }
    }

    auto fetch = [&](const std::string& q, HttpResponse& out) {
        HttpRequest req;
        req.method = "GET";
        req.url = "https://www.wowhead.com/classic/search/suggestions-template?q=" + urlEncode(q);
        req.timeoutSeconds = timeoutSec;
        req.headers.push_back({"Accept", "application/json"});
        out = httpRequest(req);
    };

    HttpResponse http;
    fetch(res.query, http);
    if (!http.ok) {
        res.error = "Wowhead unreachable: " + http.error;
        return res;
    }
    if (http.status < 200 || http.status >= 300) {
        res.error = "Wowhead returned HTTP " + std::to_string(http.status);
        return res;
    }

    res.hits = parseWowheadSuggestions(http.body, maxHits);

    if (res.hits.empty()) {
        const std::string fallback = simplifyFallbackQuery(res.query);
        if (!fallback.empty() && lower(fallback) != lower(res.query)) {
            HttpResponse http2;
            fetch(fallback, http2);
            if (http2.ok && http2.status >= 200 && http2.status < 300) {
                auto hits2 = parseWowheadSuggestions(http2.body, maxHits);
                if (!hits2.empty()) {
                    res.effectiveQuery = fallback;
                    res.hits = std::move(hits2);
                }
            }
        }
    }

    if (!res.hits.empty() && res.hits.front().summary.empty()) {
        if (const char* slug = wowheadSlug(res.hits.front().type)) {
            HttpRequest treq;
            treq.method = "GET";
            treq.url = std::string("https://nether.wowhead.com/classic/tooltip/") + slug + "/" +
                       std::to_string(res.hits.front().id);
            treq.timeoutSeconds = std::min(timeoutSec, 6);
            treq.headers.push_back({"Accept", "application/json"});
            const HttpResponse tres = httpRequest(treq);
            if (tres.ok && tres.status >= 200 && tres.status < 300) {
                res.hits.front().summary = parseWowheadTooltip(tres.body);
            }
        }
    }

    res.ok = true;
    {
        std::lock_guard<std::mutex> lk(g_cacheMu);
        if (g_wowheadCache.size() > 64) g_wowheadCache.clear();
        g_wowheadCache[cacheKey] = CacheEntry{res, std::chrono::steady_clock::now()};
    }
    return res;
}

std::string formatWowheadResult(const WowheadResult& r) {
    std::ostringstream o;
    if (!r.ok) {
        o << "Wowhead lookup failed: " << r.error << "\nSearch: " << r.searchUrl;
        return o.str();
    }
    if (r.hits.empty()) {
        o << "No direct Wowhead Classic matches for \"" << r.query << "\".\nSearch: " << r.searchUrl;
        return o.str();
    }
    o << "Wowhead Classic for \"" << r.query << "\"";
    if (r.effectiveQuery != r.query) o << " (via \"" << r.effectiveQuery << "\")";
    o << ":\n";
    for (const auto& h : r.hits) {
        o << "- [" << h.category << " #" << h.id << "] " << h.name;
        if (!h.footer.empty()) o << " (" << h.footer << ")";
        o << "\n  " << h.url << "\n";
        if (!h.summary.empty()) o << "  " << h.summary << "\n";
    }
    std::string out = o.str();
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

// ---- Auction House ----------------------------------------------------------

bool parseAhJson(const std::string& json, const std::string& fallbackItem, AhPrice& out) {
    out = AhPrice{};
    out.item = fallbackItem;
    out.source = "api";

    JsonReader r(json);
    bool anyPrice = false;
    while (!r.eof()) {
        r.ws();
        if (r.eof()) break;
        const char c = json[r.pos()];
        if (c == '"') {
            std::string key;
            if (!r.parseString(key)) break;
            if (!r.consume(':')) continue;
            const std::string lk = lower(key);
            const char vc = r.peek();
            if (vc == '"') {
                std::string val;
                if (!r.parseString(val)) break;
                if ((lk == "name" || lk == "item" || lk == "itemname" || lk == "item_name") && !val.empty()) {
                    out.item = val;
                } else if ((lk == "realm" || lk == "server") && !val.empty()) {
                    out.realm = val;
                } else if (lk == "note" || lk == "message") {
                    out.note = val;
                }
            } else if (vc == '-' || std::isdigit(static_cast<unsigned char>(vc))) {
                long long num = 0;
                if (r.parseNumber(num)) {
                    if (lk == "minbuyout" || lk == "min_buyout" || lk == "buyout" || lk == "minprice" ||
                        lk == "min_price") {
                        out.minBuyout = num;
                        anyPrice = true;
                    } else if (lk == "marketvalue" || lk == "market_value" || lk == "market" || lk == "median" ||
                               lk == "avgprice" || lk == "avg_price") {
                        out.marketValue = num;
                        anyPrice = true;
                    } else if (lk == "quantity" || lk == "qty" || lk == "numauctions" || lk == "count") {
                        out.quantity = static_cast<int>(num);
                    }
                }
            }
        } else {
            r.setPos(r.pos() + 1);
        }
    }
    return anyPrice;
}

bool lookupLocalAhScan(const fs::path& foreverDir, const std::string& query, AhPrice& out) {
    if (foreverDir.empty() || query.empty()) return false;
    std::error_code ec;
    const fs::path wtf = foreverDir / "WTF" / "Account";
    if (!fs::is_directory(wtf, ec)) return false;

    const std::string needle = lower(trim(query));
    for (const auto& acct : fs::directory_iterator(wtf, ec)) {
        if (!acct.is_directory(ec)) continue;
        const fs::path sv = acct.path() / "SavedVariables" / "Auctionator.lua";
        if (!fs::is_regular_file(sv, ec)) continue;
        const auto sz = fs::file_size(sv, ec);
        if (ec || sz == 0 || sz > 8u * 1024u * 1024u) continue;

        std::ifstream in(sv, std::ios::binary);
        if (!in) continue;
        std::string line;
        while (std::getline(in, line)) {
            const std::string ll = lower(line);
            if (ll.find(needle) == std::string::npos) continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string chunk = line.substr(eq + 1);
            for (int extra = 0; extra < 4 && chunk.find('}') == std::string::npos; ++extra) {
                std::string nxt;
                if (!std::getline(in, nxt)) break;
                chunk += " " + nxt;
            }
            for (std::size_t i = 0; i < chunk.size(); ++i) {
                if (std::isdigit(static_cast<unsigned char>(chunk[i]))) {
                    char* endp = nullptr;
                    const long long v = std::strtoll(chunk.c_str() + i, &endp, 10);
                    if (v > 0 && v < 1000000000LL) {
                        out = AhPrice{};
                        out.item = trim(query);
                        out.minBuyout = v;
                        out.source = "local";
                        out.note = "from local Auctionator SavedVariables";
                        return true;
                    }
                    break;
                }
            }
        }
    }
    return false;
}

AhResult lookupAuctionHouse(const std::string& query, const std::string& ahApiUrlTemplate,
                            const std::string& realm, const fs::path& foreverDir, int timeoutSec) {
    AhResult res;
    res.query = trim(query);
    if (res.query.empty()) {
        res.error = "Usage: /ah <item name>";
        return res;
    }

    if (!ahApiUrlTemplate.empty()) {
        std::string url = ahApiUrlTemplate;
        url = replaceAll(url, "{item}", urlEncode(res.query));
        url = replaceAll(url, "{realm}", urlEncode(realm.empty() ? "default" : realm));

        HttpRequest req;
        req.method = "GET";
        req.url = url;
        req.timeoutSeconds = timeoutSec;
        req.headers.push_back({"Accept", "application/json"});
        const HttpResponse http = httpRequest(req);
        if (!http.ok) {
            res.error = "AH API unreachable: " + http.error;
            return res;
        }
        if (http.status < 200 || http.status >= 300) {
            res.error = "AH API returned HTTP " + std::to_string(http.status);
            return res;
        }
        if (parseAhJson(http.body, res.query, res.price)) {
            if (res.price.realm.empty()) res.price.realm = realm;
            res.ok = true;
            return res;
        }
        res.error = "No price fields found in AH API response for \"" + res.query + "\".";
        return res;
    }

    if (lookupLocalAhScan(foreverDir, res.query, res.price)) {
        if (res.price.realm.empty()) res.price.realm = realm;
        res.ok = true;
        return res;
    }

    res.error = "No AH endpoint configured and no local Auctionator scan matched \"" + res.query +
                "\". Set ah_api_url in config.ini (e.g. ah_api_url = https://api.example/ah?realm={realm}&item={item}) "
                "or run an in-game Auctionator scan.";
    return res;
}

std::string formatAhResult(const AhResult& r) {
    if (!r.ok) return r.error;
    std::ostringstream o;
    o << "AH: " << r.price.item;
    if (!r.price.realm.empty()) o << " (" << r.price.realm << ")";
    o << "\n";
    if (r.price.minBuyout >= 0) o << "  Min buyout:   " << formatMoney(r.price.minBuyout) << "\n";
    if (r.price.marketValue >= 0) o << "  Market value: " << formatMoney(r.price.marketValue) << "\n";
    if (r.price.quantity >= 0) o << "  Quantity:     " << r.price.quantity << "\n";
    if (!r.price.note.empty()) o << "  Note:         " << r.price.note << "\n";
    std::string out = o.str();
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

// ---- Armory, Logs & Context Summaries ---------------------------------------

std::string formatTemplateUrl(const std::string& tmpl, const Snapshot& s, const std::string& region) {
    if (tmpl.empty() || s.name.empty()) return {};
    std::string url = tmpl;
    url = replaceAll(url, "{name}", urlEncode(s.name));
    url = replaceAll(url, "{realm}", urlEncode(s.realm.empty() ? "unknown" : s.realm));
    url = replaceAll(url, "{region}", urlEncode(region.empty() ? "us" : region));
    return url;
}

std::string formatCharacterStatus(const GameContext& ctx, const std::string& armoryUrl,
                                  const std::string& wclUrl) {
    std::ostringstream o;
    if (!ctx.hasSnapshot || !ctx.snapshot.valid) {
        o << "No character snapshot yet. Install the companion addon (--install-addon) and type /reload in game.";
        return o.str();
    }
    const Snapshot& s = ctx.snapshot;
    o << s.name;
    if (!s.realm.empty()) o << "-" << s.realm;
    o << " — Level " << s.level << " " << s.klass;
    if (!s.faction.empty()) o << " (" << s.faction << ")";
    o << "\nZone: " << (s.zone.empty() ? "?" : s.zone);
    if (!s.subzone.empty() && s.subzone != s.zone) o << " / " << s.subzone;
    if (s.hasCoords) {
        char buf[48];
        std::snprintf(buf, sizeof buf, " (%.1f, %.1f)", s.x, s.y);
        o << buf;
    }
    if (s.hasBags) {
        o << "\nBags: " << s.bagUsed << "/" << s.bagSlots << " used  |  Money: " << formatMoney(s.money);
    }
    o << "\nQuests: " << s.quests.size() << " active";
    if (!ctx.snapshotAge.empty()) o << "  |  Snapshot: " << ctx.snapshotAge;
    if (const std::string u = formatTemplateUrl(armoryUrl, s); !u.empty()) o << "\nArmory: " << u;
    if (const std::string u = formatTemplateUrl(wclUrl, s); !u.empty()) o << "\nLogs:   " << u;
    return o.str();
}

std::string formatQuestSummary(const GameContext& ctx) {
    if (!ctx.hasSnapshot || !ctx.snapshot.valid) {
        return "No addon snapshot found yet. Install the companion addon and /reload in game.";
    }
    const Snapshot& s = ctx.snapshot;
    if (s.quests.empty()) return "Your quest log is empty in the latest snapshot.";
    std::ostringstream o;
    o << "Active quests (" << s.quests.size() << ") in " << (s.zone.empty() ? "?" : s.zone) << ":\n";
    for (const auto& q : s.quests) {
        o << "- " << q.title;
        if (q.level > 0) o << " [L" << q.level << "]";
        if (q.complete) o << " (complete)";
        else if (!q.objectives.empty()) o << ": " << questProgress(q);
        if (q.questID > 0) o << "  https://www.wowhead.com/classic/quest=" << q.questID;
        o << "\n";
    }
    std::string out = o.str();
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::string formatCombatSummary(const GameContext& ctx) {
    std::ostringstream o;
    if (!ctx.logFound) {
        return "No combat log found. Type /combatlog in WoW to enable combat logging.";
    }
    o << "Combat log: " << (ctx.logLive ? "LIVE" : "idle");
    if (!ctx.logZone.empty()) o << "  |  Zone: " << ctx.logZone;
    if (ctx.tracked) return o.str() + "\n" + (ctx.combatSummary.empty() ? std::string("No fights recorded this session.") : ctx.combatSummary.substr(0, ctx.combatSummary.size() - 1));
    if (ctx.recentCombat.empty()) {
        o << "\nNo recent combat events.";
        return o.str();
    }
    int deaths = 0;
    for (const auto& e : ctx.recentCombat)
        if (e.event == "UNIT_DIED" || e.event == "PARTY_KILL") ++deaths;
    o << "  |  Recent events: " << ctx.recentCombat.size() << " (" << deaths << " kills/deaths)\n";
    const std::size_t n = ctx.recentCombat.size();
    const std::size_t start = n > 8 ? n - 8 : 0;
    for (std::size_t i = start; i < n; ++i) {
        const auto& e = ctx.recentCombat[i];
        o << "- " << e.time << " " << e.event;
        if (!e.source.empty()) o << " " << e.source;
        if (!e.dest.empty() && e.dest != e.source) o << " -> " << e.dest;
        o << "\n";
    }
    std::string out = o.str();
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::string extractLookupQuery(const std::string& question) {
    const std::string q = trim(question);
    if (q.size() < 4 || q[0] == '/') return {};

    const auto q1 = q.find('"');
    if (q1 != std::string::npos) {
        const auto q2 = q.find('"', q1 + 1);
        if (q2 != std::string::npos && q2 > q1 + 2 && q2 - q1 <= 60) {
            return trim(q.substr(q1 + 1, q2 - q1 - 1));
        }
    }

    const std::string lq = lower(q);
    static const char* kTriggers[] = {
        "where is ", "where's ", "wheres ", "who drops ", "where does ", "how do i do ",
        "how to complete ", "quest ", "item ", "mob ", "npc ", "boss ", "price of "
    };
    for (const char* trig : kTriggers) {
        const auto pos = lq.find(trig);
        if (pos != std::string::npos) {
            std::string rest = trim(q.substr(pos + std::char_traits<char>::length(trig)));
            while (!rest.empty() && (rest.back() == '?' || rest.back() == '!' || rest.back() == '.'))
                rest.pop_back();
            for (const char* stop : {" drop", " located", " spawn", " in classic", " in wow"}) {
                const auto sp = lower(rest).find(stop);
                if (sp != std::string::npos && sp > 2) rest = trim(rest.substr(0, sp));
            }
            if (rest.size() >= 3 && rest.size() <= 48) return rest;
        }
    }
    return {};
}

}  // namespace hv
