#include "saved_vars.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace hv {

namespace {

constexpr std::size_t kMaxFileBytes = 8u * 1024u * 1024u;
constexpr int kMaxDepth = 32;
constexpr std::size_t kMaxNodes = 200000;

struct Value {
    enum class Type { Nil, Bool, Number, String, Table } type = Type::Nil;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<std::pair<std::string, Value>> table;  // keys: string, or decimal index

    const Value* get(const std::string& key) const {
        if (type != Type::Table) return nullptr;
        for (const auto& [k, v] : table)
            if (k == key) return &v;
        return nullptr;
    }
    std::string asString() const { return type == Type::String ? str : std::string(); }
    double asNumber() const { return type == Type::Number ? num : 0.0; }
    bool asBool() const { return type == Type::Bool && b; }
};

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s) {}

    // Finds "HermesValeDB = {" at a statement boundary and parses it.
    bool parseRoot(Value& out, std::string& error, const std::string& kName = "HermesValeDB") {
        std::size_t pos = 0;
        while ((pos = s_.find(kName, pos)) != std::string::npos) {
            const bool boundary = pos == 0 || !(std::isalnum(static_cast<unsigned char>(s_[pos - 1])) ||
                                                s_[pos - 1] == '_');
            std::size_t after = pos + kName.size();
            while (after < s_.size() && (s_[after] == ' ' || s_[after] == '\t')) ++after;
            if (boundary && after < s_.size() && s_[after] == '=' &&
                (after + 1 >= s_.size() || s_[after + 1] != '=')) {
                i_ = after + 1;
                skip();
                if (!parseValue(out, 0)) {
                    error = error_;
                    return false;
                }
                return true;
            }
            pos += kName.size();
        }
        error = "HermesValeDB assignment not found";
        return false;
    }

private:
    const std::string& s_;
    std::size_t i_ = 0;
    std::size_t nodes_ = 0;
    std::string error_;

    bool fail(const std::string& msg) {
        if (error_.empty()) error_ = msg + " at byte " + std::to_string(i_);
        return false;
    }

    void skip() {
        while (i_ < s_.size()) {
            const char c = s_[i_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++i_;
            } else if (c == '-' && i_ + 1 < s_.size() && s_[i_ + 1] == '-') {
                i_ += 2;
                if (i_ + 1 < s_.size() && s_[i_] == '[' && s_[i_ + 1] == '[') {  // long comment
                    const auto end = s_.find("]]", i_ + 2);
                    i_ = end == std::string::npos ? s_.size() : end + 2;
                } else {
                    while (i_ < s_.size() && s_[i_] != '\n') ++i_;
                }
            } else {
                break;
            }
        }
    }

    bool parseValue(Value& v, int depth) {
        if (depth > kMaxDepth) return fail("nesting too deep");
        if (++nodes_ > kMaxNodes) return fail("too many values");
        skip();
        if (i_ >= s_.size()) return fail("unexpected end of file");
        const char c = s_[i_];
        if (c == '{') return parseTable(v, depth);
        if (c == '"' || c == '\'') return parseString(v);
        if (s_.compare(i_, 4, "true") == 0) { v.type = Value::Type::Bool; v.b = true; i_ += 4; return true; }
        if (s_.compare(i_, 5, "false") == 0) { v.type = Value::Type::Bool; v.b = false; i_ += 5; return true; }
        if (s_.compare(i_, 3, "nil") == 0) { v.type = Value::Type::Nil; i_ += 3; return true; }
        return parseNumber(v);
    }

    bool parseNumber(Value& v) {
        const char* start = s_.c_str() + i_;
        char* end = nullptr;
        const double d = std::strtod(start, &end);
        if (end == start) return fail("unexpected character");
        i_ += static_cast<std::size_t>(end - start);
        v.type = Value::Type::Number;
        v.num = d;
        return true;
    }

    bool parseString(Value& v) {
        const char quote = s_[i_++];
        std::string out;
        while (i_ < s_.size()) {
            char c = s_[i_++];
            if (c == quote) {
                v.type = Value::Type::String;
                v.str = std::move(out);
                return true;
            }
            if (c == '\n') return fail("newline in string");
            if (c != '\\') { out += c; continue; }
            if (i_ >= s_.size()) break;
            c = s_[i_++];
            switch (c) {
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'a': out += '\a'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'v': out += '\v'; break;
                case '\n': out += '\n'; break;
                case '\r': if (i_ < s_.size() && s_[i_] == '\n') ++i_; out += '\n'; break;
                case 'x': {
                    if (i_ + 1 >= s_.size()) return fail("bad hex escape");
                    const std::string hex = s_.substr(i_, 2);
                    char* end = nullptr;
                    const long h = std::strtol(hex.c_str(), &end, 16);
                    if (end != hex.c_str() + 2) return fail("bad hex escape");
                    out += static_cast<char>(h);
                    i_ += 2;
                    break;
                }
                default:
                    if (c >= '0' && c <= '9') {  // decimal escape, up to 3 digits
                        int val = c - '0';
                        for (int k = 0; k < 2 && i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9'; ++k)
                            val = val * 10 + (s_[i_++] - '0');
                        out += static_cast<char>(val & 0xFF);
                    } else {
                        out += c;  // \\, \", \' and anything else: literal
                    }
            }
        }
        return fail("unterminated string");
    }

    bool parseTable(Value& v, int depth) {
        ++i_;  // '{'
        v.type = Value::Type::Table;
        long long nextIndex = 1;
        while (true) {
            skip();
            if (i_ >= s_.size()) return fail("unterminated table");
            if (s_[i_] == '}') { ++i_; return true; }

            std::string key;
            bool haveKey = false;
            if (s_[i_] == '[') {
                ++i_;
                Value kv;
                if (!parseValue(kv, depth + 1)) return false;
                skip();
                if (i_ >= s_.size() || s_[i_] != ']') return fail("expected ]");
                ++i_;
                skip();
                if (i_ >= s_.size() || s_[i_] != '=') return fail("expected =");
                ++i_;
                if (kv.type == Value::Type::String) key = kv.str;
                else if (kv.type == Value::Type::Number) key = std::to_string(static_cast<long long>(kv.num));
                else return fail("unsupported table key");
                haveKey = true;
            } else if (std::isalpha(static_cast<unsigned char>(s_[i_])) || s_[i_] == '_') {
                // Bare identifier key: name = value
                const std::size_t start = i_;
                while (i_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[i_])) || s_[i_] == '_')) ++i_;
                const std::string ident = s_.substr(start, i_ - start);
                skip();
                if (i_ < s_.size() && s_[i_] == '=' && (i_ + 1 >= s_.size() || s_[i_ + 1] != '=')) {
                    ++i_;
                    key = ident;
                    haveKey = true;
                } else {
                    i_ = start;  // a bare value such as true/false/nil
                }
            }

            Value item;
            if (!parseValue(item, depth + 1)) return false;
            if (!haveKey) key = std::to_string(nextIndex++);
            v.table.emplace_back(std::move(key), std::move(item));

            skip();
            if (i_ < s_.size() && (s_[i_] == ',' || s_[i_] == ';')) ++i_;
        }
    }
};

std::string str(const Value* v) { return v ? v->asString() : std::string(); }
long long num(const Value* v) { return v ? static_cast<long long>(v->asNumber()) : 0; }

}  // namespace

SnapshotResult parseSavedVariables(const std::string& text) {
    SnapshotResult r;
    if (text.size() > kMaxFileBytes) {
        r.error = "SavedVariables file too large";
        return r;
    }
    Parser p(text);
    Value root;
    if (!p.parseRoot(root, r.error)) return r;
    if (root.type != Value::Type::Table) {
        r.error = "HermesValeDB is not a table";
        return r;
    }

    Snapshot& s = r.snapshot;
    s.valid = true;
    s.addonVersion = str(root.get("version"));
    s.reason = str(root.get("reason"));
    s.updated = num(root.get("updated"));

    if (const Value* c = root.get("character")) {
        s.name = str(c->get("name"));
        s.realm = str(c->get("realm"));
        s.klass = str(c->get("class"));
        s.classFile = str(c->get("classFile"));
        s.faction = str(c->get("faction"));
        s.race = str(c->get("race"));
        s.raceFile = str(c->get("raceFile"));
        s.sex = str(c->get("sex"));
        s.level = static_cast<int>(num(c->get("level")));
        s.xp = num(c->get("xp"));
        s.xpMax = num(c->get("xpMax"));
    }
    if (const Value* z = root.get("zone")) {
        s.zone = str(z->get("name"));
        s.subzone = str(z->get("subzone"));
        s.mapName = str(z->get("mapName"));
        s.mapID = num(z->get("mapID"));
        const Value* x = z->get("x");
        const Value* y = z->get("y");
        if (x && y && x->type == Value::Type::Number && y->type == Value::Type::Number) {
            s.hasCoords = true;
            s.x = x->num;
            s.y = y->num;
        }
    }
    if (const Value* q = root.get("quests"); q && q->type == Value::Type::Table) {
        for (const auto& [k, item] : q->table) {
            if (item.type != Value::Type::Table) continue;
            Quest quest;
            quest.title = str(item.get("title"));
            quest.questID = num(item.get("questID"));
            quest.level = static_cast<int>(num(item.get("level")));
            if (const Value* done = item.get("complete")) quest.complete = done->asBool();
            quest.turnIn = str(item.get("turnIn"));
            if (const Value* os = item.get("objectives"); os && os->type == Value::Type::Table) {
                for (const auto& [ok, o] : os->table) {
                    if (o.type != Value::Type::Table || quest.objectives.size() >= 8) continue;
                    Objective ob{str(o.get("text")), str(o.get("type")), static_cast<int>(num(o.get("have"))), static_cast<int>(num(o.get("need")))};
                    if (const Value* fin = o.get("done")) ob.done = fin->asBool();
                    if (!ob.text.empty()) quest.objectives.push_back(std::move(ob));
                }
            }
            if (!quest.title.empty() || quest.questID != 0) s.quests.push_back(std::move(quest));
        }
    }
    if (const Value* b = root.get("bags")) {
        s.hasBags = true;
        s.bagSlots = static_cast<int>(num(b->get("slots")));
        s.bagUsed = static_cast<int>(num(b->get("used")));
        s.money = num(b->get("money"));
    }
    if (const Value* g = root.get("gear"); g && g->type == Value::Type::Table) {
        s.gearCount = static_cast<int>(g->table.size());
    }
    if (const Value* all = root.get("xpLedger"); all && !s.name.empty())
        if (const Value* book = all->get(s.name); book && book->type == Value::Type::Table)
            for (const auto& [zone, row] : book->table) s.xpLedger[zone] = {num(row.get("xp")), num(row.get("secs"))};

    r.ok = true;
    return r;
}

bool parseQuestData(const std::string& text, std::vector<QuestEntry>& out) {
    out.clear();
    if (text.size() > kMaxFileBytes) return false;
    Parser p(text);
    Value root;
    std::string error;
    if (!p.parseRoot(root, error, "HermesValeQuestData") || root.type != Value::Type::Table)
        return false;
    for (const auto& [key, item] : root.table) {
        if (item.type != Value::Type::Table) continue;
        QuestEntry e;
        e.quest = str(item.get("quest"));
        e.npc = str(item.get("npc"));
        e.role = str(item.get("role"));
        e.zone = str(item.get("zone"));
        e.note = str(item.get("note"));
        e.source = str(item.get("source"));
        const Value* x = item.get("x");
        const Value* y = item.get("y");
        if (x && y && x->type == Value::Type::Number && y->type == Value::Type::Number &&
            std::isfinite(x->num) && std::isfinite(y->num)) {
            e.hasCoords = true;
            e.x = x->num;
            e.y = y->num;
        }
        if (const Value* k = item.get("keywords"); k && k->type == Value::Type::Table) {
            for (const auto& [index, word] : k->table)
                if (word.type == Value::Type::String) e.keywords.push_back(word.str);
        }
        if (!e.quest.empty() || !e.npc.empty()) out.push_back(std::move(e));
    }
    return true;
}

SnapshotResult loadSavedVariables(const std::filesystem::path& file) {
    SnapshotResult r;
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) {
        r.error = "cannot stat SavedVariables file";
        return r;
    }
    if (size > kMaxFileBytes) {
        r.error = "SavedVariables file too large";
        return r;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        r.error = "cannot open SavedVariables file";
        return r;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    return parseSavedVariables(ss.str());
}

std::string formatMoney(long long copper) {
    const long long g = copper / 10000;
    const long long s = (copper / 100) % 100;
    const long long c = copper % 100;
    std::string out;
    if (g) out += std::to_string(g) + "g ";
    if (g || s) out += std::to_string(s) + "s ";
    out += std::to_string(c) + "c";
    return out;
}

}  // namespace hv
