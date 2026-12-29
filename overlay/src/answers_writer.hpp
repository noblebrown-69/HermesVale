// Atomic writer for Interface/AddOns/HermesVale/Answers.lua.
//
// WoW addons cannot read arbitrary files at runtime, only Lua files listed in
// the .toc at login or /reload (the WeakAuras Companion pattern). The HUD
// writes recent bot answers here atomically (temp file + rename) so the player
// can pull them into the in-game panel with one /reload.

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace hv {

struct AnswerRecord {
    std::string tag;       // 6-hex tag from [HV:bot#tag], or ""
    std::string bot;       // bot id (lowercased)
    std::string botName;   // display name (e.g. "Igrushka")
    std::string question;
    std::string answer;
    std::int64_t time = 0; // unix epoch seconds
};

// Escapes a string for a double-quoted Lua string literal.
std::string escapeLuaString(const std::string& s);

// Renders Answers.lua defining HermesValeAnswers = { ... }.
std::string renderAnswersLua(const std::vector<AnswerRecord>& records);

// Writes Answers.lua atomically via a sibling .tmp file and rename.
bool writeAnswersLuaAtomic(const std::filesystem::path& path,
                           const std::vector<AnswerRecord>& records,
                           std::string& err);

// Parses records previously written by renderAnswersLua().
std::vector<AnswerRecord> parseAnswersLua(const std::string& content);

class AnswersStore {
public:
    static constexpr std::size_t kMaxAnswers = 20;

    void add(AnswerRecord rec);
    void loadIfPresent(const std::filesystem::path& path);
    bool save(const std::filesystem::path& path, std::string& err) const;

    const std::vector<AnswerRecord>& records() const { return records_; }
    void clear() { records_.clear(); }

private:
    std::vector<AnswerRecord> records_;
};

}  // namespace hv
