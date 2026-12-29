#include "answers_writer.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace hv {

std::string escapeLuaString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (std::size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') continue;
            out += "\\n";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c == '\\') {
            out += "\\\\";
        } else if (c == '"') {
            out += "\\\"";
        } else if (c < 0x20 || c == 0x7f) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\%03u", static_cast<unsigned>(c));
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string renderAnswersLua(const std::vector<AnswerRecord>& records) {
    std::ostringstream os;
    os << "-- In-game answers written by the HermesVale desktop HUD.\n";
    os << "-- Do not edit by hand; kept to the last " << AnswersStore::kMaxAnswers
       << " answers and loaded on /reload.\n";
    os << "HermesValeAnswers = {\n";
    for (const auto& r : records) {
        os << "    {\n";
        os << "        tag = \"" << escapeLuaString(r.tag) << "\",\n";
        os << "        bot = \"" << escapeLuaString(r.bot) << "\",\n";
        os << "        botName = \"" << escapeLuaString(r.botName.empty() ? r.bot : r.botName) << "\",\n";
        os << "        question = \"" << escapeLuaString(r.question) << "\",\n";
        os << "        answer = \"" << escapeLuaString(r.answer) << "\",\n";
        os << "        time = " << r.time << ",\n";
        os << "    },\n";
    }
    os << "}\n";
    return os.str();
}

bool writeAnswersLuaAtomic(const fs::path& path,
                           const std::vector<AnswerRecord>& records,
                           std::string& err) {
    std::error_code ec;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), ec);
        if (ec) {
            err = "failed to create directory " + path.parent_path().string() + ": " + ec.message();
            return false;
        }
    }
    fs::path tmp = path;
    tmp += ".tmp";
    const std::string body = renderAnswersLua(records);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            err = "failed to open temp file " + tmp.string();
            return false;
        }
        out.write(body.data(), static_cast<std::streamsize>(body.size()));
        out.flush();
        if (!out.good()) {
            err = "failed to write temp file " + tmp.string();
            out.close();
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        err = "failed to rename " + tmp.string() + " to " + path.string() + ": " + ec.message();
        fs::remove(tmp, ec);
        return false;
    }
    err.clear();
    return true;
}

namespace {

std::string unescapeLuaString(const std::string& s, std::size_t& pos) {
    // Assumes s[pos] == '"'
    std::string out;
    if (pos >= s.size() || s[pos] != '"') return out;
    ++pos;
    while (pos < s.size()) {
        const char c = s[pos++];
        if (c == '"') break;
        if (c == '\\' && pos < s.size()) {
            const char n = s[pos++];
            if (n == 'n') out.push_back('\n');
            else if (n == 't') out.push_back('\t');
            else if (n == 'r') out.push_back('\r');
            else if (n == '\\') out.push_back('\\');
            else if (n == '"') out.push_back('"');
            else if (n >= '0' && n <= '9') {
                int val = n - '0';
                for (int k = 0; k < 2 && pos < s.size() && s[pos] >= '0' && s[pos] <= '9'; ++k) {
                    val = val * 10 + (s[pos++] - '0');
                }
                out.push_back(static_cast<char>(val & 0xff));
            } else {
                out.push_back(n);
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool extractField(const std::string& block, const std::string& key, std::string& out) {
    const std::string needle = key + " = \"";
    const auto p = block.find(needle);
    if (p == std::string::npos) return false;
    std::size_t pos = p + key.size() + 3;  // points at '"'
    out = unescapeLuaString(block, pos);
    return true;
}

std::int64_t extractIntField(const std::string& block, const std::string& key) {
    const std::string needle = key + " = ";
    const auto p = block.find(needle);
    if (p == std::string::npos) return 0;
    std::size_t pos = p + needle.size();
    std::int64_t val = 0;
    bool neg = false;
    if (pos < block.size() && block[pos] == '-') { neg = true; ++pos; }
    while (pos < block.size() && block[pos] >= '0' && block[pos] <= '9') {
        val = val * 10 + (block[pos++] - '0');
    }
    return neg ? -val : val;
}

}  // namespace

std::vector<AnswerRecord> parseAnswersLua(const std::string& content) {
    std::vector<AnswerRecord> out;
    const auto start = content.find("HermesValeAnswers");
    if (start == std::string::npos) return out;
    const auto open = content.find('{', start);
    if (open == std::string::npos) return out;

    std::size_t pos = open + 1;
    while (pos < content.size()) {
        const auto blkStart = content.find('{', pos);
        if (blkStart == std::string::npos) break;
        // Find matching '}' outside quoted strings.
        std::size_t i = blkStart + 1;
        bool inStr = false;
        while (i < content.size()) {
            const char c = content[i];
            if (inStr) {
                if (c == '\\' && i + 1 < content.size()) { i += 2; continue; }
                if (c == '"') inStr = false;
            } else {
                if (c == '"') inStr = true;
                else if (c == '}') break;
            }
            ++i;
        }
        if (i >= content.size()) break;
        const std::string block = content.substr(blkStart + 1, i - blkStart - 1);
        AnswerRecord r;
        const bool hasQ = extractField(block, "question", r.question);
        const bool hasA = extractField(block, "answer", r.answer);
        if (hasQ || hasA) {
            extractField(block, "tag", r.tag);
            extractField(block, "bot", r.bot);
            extractField(block, "botName", r.botName);
            r.time = extractIntField(block, "time");
            out.push_back(std::move(r));
        }
        pos = i + 1;
    }
    return out;
}

void AnswersStore::add(AnswerRecord rec) {
    if (!rec.tag.empty()) {
        for (auto& existing : records_) {
            if (existing.tag == rec.tag) {
                existing = std::move(rec);
                return;
            }
        }
    }
    records_.push_back(std::move(rec));
    if (records_.size() > kMaxAnswers) {
        records_.erase(records_.begin(),
                       records_.begin() + static_cast<std::ptrdiff_t>(records_.size() - kMaxAnswers));
    }
}

void AnswersStore::loadIfPresent(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return;
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    auto loaded = parseAnswersLua(ss.str());
    records_.clear();
    for (auto& r : loaded) add(std::move(r));
}

bool AnswersStore::save(const fs::path& path, std::string& err) const {
    return writeAnswersLuaAtomic(path, records_, err);
}

}  // namespace hv
