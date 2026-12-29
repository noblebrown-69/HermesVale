#include "bot_router.hpp"
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "http_client.hpp"
#include "wow_lookup.hpp"
#include "wow_paths.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string_view>

namespace hv {

namespace {

std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(first, last - first + 1));
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool parseBool(const std::string& v, bool fallback) {
    const std::string lv = lower(trim(v));
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return true;
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return false;
    return fallback;
}

// Design note: the JSON helpers here (and the scanner below) are hand-rolled on
// purpose, a zero-external-header tradeoff. It keeps the single binary lean with
// zero extra dependencies and handles UTF-16 surrogate pairs correctly, at the
// cost of assuming well-formed JSON responses. Swap in nlohmann/json later if
// stricter parsing of malformed replies is ever needed.
std::string jsonEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    o += buf;
                } else {
                    o += static_cast<char>(c);
                }
        }
    }
    return o;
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

struct JsonStringHit {
    std::string key;
    std::string value;
    int depth;
};

class JsonScan {
public:
    explicit JsonScan(const std::string& s) : s_(s) {}

    std::vector<JsonStringHit> strings() {
        std::vector<JsonStringHit> hits;
        scan(hits);
        return hits;
    }

private:
    const std::string& s_;
    std::size_t i_ = 0;

    void ws() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }

    bool parseString(std::string& out) {
        if (i_ >= s_.size() || s_[i_] != '"') return false;
        ++i_;
        out.clear();
        while (i_ < s_.size()) {
            char c = s_[i_++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (i_ >= s_.size()) return false;
            c = s_[i_++];
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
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
                default: out += c;
            }
        }
        return false;
    }

    void scan(std::vector<JsonStringHit>& hits) {
        int depth = 0;
        while (i_ < s_.size()) {
            ws();
            if (i_ >= s_.size()) return;
            const char c = s_[i_];
            if (c == '{' || c == '[') { ++depth; ++i_; continue; }
            if (c == '}' || c == ']') { --depth; ++i_; continue; }
            if (c == '"') {
                std::string str;
                if (!parseString(str)) return;
                ws();
                if (i_ < s_.size() && s_[i_] == ':') {
                    ++i_;
                    ws();
                    if (i_ < s_.size() && s_[i_] == '"') {
                        std::string val;
                        if (!parseString(val)) return;
                        hits.push_back({str, val, depth});
                    }
                }
                continue;
            }
            ++i_;
        }
    }
};

}  // namespace

bool parseAppConfig(const std::string& text, AppConfig& out, std::string& error) {
    std::istringstream in(text);
    std::string line;
    int lineno = 0;
    BotProfile* section = nullptr;
    bool inDiscordSection = false, inMonitor = false;
    while (std::getline(in, line)) {
        ++lineno;
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        const std::string where = "line " + std::to_string(lineno) + ": ";

        if (t[0] == '[') {
            if (t.back() != ']') { error = where + "unterminated section"; return false; }
            const std::string name = trim(t.substr(1, t.size() - 2));
            section = nullptr;
            inDiscordSection = false;
            inMonitor = name == "monitor";
            if (inMonitor) {
            } else if (name == "discord") {
                inDiscordSection = true;
            } else if (name.rfind("bot.", 0) == 0 && name.size() > 4) {
                const std::string id = name.substr(4);
                auto it = std::find_if(out.bots.begin(), out.bots.end(),
                                       [&](const BotProfile& b) { return b.id == id; });
                if (it == out.bots.end()) {
                    BotProfile b;
                    b.id = id;
                    b.name = id;
                    b.kind = BotKind::OpenAI;
                    out.bots.push_back(b);
                    section = &out.bots.back();
                } else {
                    section = &*it;
                }
            } else if (name != "overlay" && name != "general" && name != "lookups") {
                out.warnings.push_back(where + "unknown section [" + name + "] ignored");
            }
            continue;
        }

        const auto eq = t.find('=');
        if (eq == std::string::npos || trim(t.substr(0, eq)).empty()) {
            error = where + "expected key = value";
            return false;
        }
        const std::string key = lower(trim(t.substr(0, eq)));
        std::string value = trim(t.substr(eq + 1));
        if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                                  (value.front() == '\'' && value.back() == '\'')))
            value = value.substr(1, value.size() - 2);

        if (section) {
            if (key == "name") section->name = value;
            else if (key == "kind" || key == "type") {
                const std::string k = lower(value);
                if (k == "demo" || k == "offline") section->kind = BotKind::Demo;
                else if (k == "hermes_local" || k == "hermes-local" || k == "hermes") section->kind = BotKind::HermesLocal;
                else if (k == "openai" || k == "openai-compatible" || k == "local") section->kind = BotKind::OpenAI;
                else if (k == "webhook") section->kind = BotKind::Webhook;
                else if (k == "discord") section->kind = BotKind::Discord;
                else out.warnings.push_back(where + "unknown bot kind '" + value + "'");
            }
            else if (key == "url" || key == "endpoint") section->url = value;
            else if (key == "model") section->model = value;
            else if (key == "profile" || key == "hermes_profile") section->profile = value;
            else if (key == "api_key_env") section->apiKeyEnv = value;
            else if (key == "api_key_file") section->apiKeyFile = value;
            else if (key == "api_key_var") section->apiKeyVar = value;
            else if (key == "session_id" || key == "hermes_session_id") section->sessionId = value;
            else if (key == "cli" || key == "hermes_cli") section->cliPath = value;
            else if (key == "api_key") out.warnings.push_back(where + "api_key ignored; use api_key_env or api_key_file so keys never sit in config.ini");
            else if (key == "auth_header") section->authHeader = value;
            else if (key == "timeout") section->timeoutSeconds = std::max(1, std::atoi(value.c_str()));
            else if (key == "persona" || key == "system" || key == "system_prompt") section->persona = value;
            else if (key == "player_name" || key == "player") section->playerName = value;
            else if (key == "header") section->header = value;
            else if (key == "voice_rules") section->voiceRules = value;
            else if (key == "discord_user_id" || key == "user_id" || key == "bot_id") {
                section->discordUserId = extractDiscordUserId(value);
                if (section->discordUserId.empty()) section->discordUserId = value;
            }
            else if (key == "mention" || key == "discord_mention") {
                section->discordMention = value;
                if (section->discordUserId.empty()) section->discordUserId = extractDiscordUserId(value);
            }
            else if (key == "channel_id" || key == "discord_channel_id") section->discordChannelId = value;
            else out.warnings.push_back(where + "unknown bot key '" + key + "' ignored");
            continue;
        }

        if (inMonitor) {
            MonitorConfig& m = out.monitor;
            if (key == "enabled") m.enabled = parseBool(value, false);
            else if (key == "discord_token_file") m.tokenFile = value.rfind("~/", 0) == 0 ? resolveJournalDir(value, "", "").string() : value;
            else if (key == "channel_id") m.channelId = value;
            else if (key == "reviewer_user_id") m.reviewerId = value;
            else if (key == "reviewer_name") m.reviewerName = value;
            else if (key == "include_context") m.includeContext = parseBool(value, true);
            else if (key == "inject_notes") m.injectNotes = parseBool(value, true);
            else if (key == "api_base") m.apiBase = value;
            else out.warnings.push_back(where + "unknown [monitor] key '" + key + "' ignored");
            continue;
        }

        if (inDiscordSection) {
            if (key == "channel_id") out.discord.channelId = value;
            else if (key == "bot_token_env" || key == "token_env") out.discord.botTokenEnv = value;
            else if (key == "bot_token_file" || key == "token_file") out.discord.botTokenFile = value;
            else if (key == "bot_token_file_key" || key == "token_file_key") out.discord.botTokenFileKey = value;
            else if (key == "bot_token" || key == "token") out.warnings.push_back(where + "bot_token ignored; use bot_token_env or bot_token_file so tokens never sit in config.ini");
            else if (key == "webhook_url_env") out.discord.webhookUrlEnv = value;
            else if (key == "webhook_url_file") out.discord.webhookUrlFile = value;
            else if (key == "webhook_url") out.warnings.push_back(where + "webhook_url ignored; use webhook_url_env or webhook_url_file so secrets never sit in config.ini");
            else if (key == "poll_interval_ms" || key == "poll_ms") out.discord.pollIntervalMs = std::clamp(std::atoi(value.c_str()), 300, 10000);
            else if (key == "timeout") out.discord.timeoutSeconds = std::max(1, std::atoi(value.c_str()));
            else if (key == "api_base") out.discord.apiBase = value;
            else out.warnings.push_back(where + "unknown [discord] key '" + key + "' ignored");
            continue;
        }

        if (key == "text_brightness") {
            const float t = std::strtof(value.c_str(), nullptr);
            if (t > 0.0f) out.textBrightness = std::clamp(t > 1.0f ? t / 100.0f : t, 0.60f, 1.0f);
        } else if (key == "opacity") {
            const float o = std::strtof(value.c_str(), nullptr);
            if (o > 0.0f) out.opacity = std::clamp(o > 1.0f ? o / 100.0f : o, 0.20f, 1.0f);
        } else if (key == "active_bot" || key == "default_bot" || key == "bot") {
            out.activeBot = value;
        } else if (key == "player_name" || key == "player") {
            out.playerName = value;
        } else if (key == "voice_rules") {
            out.voiceRules = value;
        } else if (key == "header") {
            out.header = value;
        } else if (key == "wow_root") {
            out.wowRoot = value;
        } else if (key == "watch_mode") {
            out.watchMode = parseBool(value, out.watchMode);
        } else if (key == "journal_dir") {
            out.journalDir = value;
        } else if (key == "death_tips") {
            out.deathTips = parseBool(value, true);
        } else if (key == "debrief") {
            out.debrief = parseBool(value, true);
        } else if (key == "debrief_idle_minutes") {
            out.debriefIdleMinutes = std::clamp(std::atoi(value.c_str()), 2, 240);
        } else if (key == "auto_wowhead") {
            out.autoWowhead = parseBool(value, out.autoWowhead);
        } else if (key == "builtin_bots") {
            out.builtinBots = parseBool(value, out.builtinBots);
        } else if (key == "ah_api_url") {
            out.ahApiUrl = value;
        } else if (key == "armory_url") {
            out.armoryUrl = value;
        } else if (key == "warcraftlogs_url") {
            out.warcraftlogsUrl = value;
        } else if (key == "hud_hotkey") {
            out.hudHotkey = value;
        } else if (key == "dock_enabled" || key == "dock") {
            out.dockEnabled = parseBool(value, true);
        } else if (key == "dock_offset_x") {
            out.dockOffsetX = std::clamp(std::atoi(value.c_str()), -2000, 2000);
        } else if (key == "dock_offset_y") {
            out.dockOffsetY = std::clamp(std::atoi(value.c_str()), -2000, 2000);
        } else {
            out.warnings.push_back(where + "unknown key '" + key + "' ignored");
        }
    }
    return true;
}

bool loadAppConfig(const std::filesystem::path& file, AppConfig& out, std::string& error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) { error = "cannot open config file"; return false; }
    std::stringstream ss;
    ss << in.rdbuf();
    return parseAppConfig(ss.str(), out, error);
}

std::filesystem::path findConfigFile(const std::string& explicitPath,
                                     const std::filesystem::path& exeDir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> candidates;
    if (!explicitPath.empty()) return explicitPath;
    if (auto env = envOrEmpty("HV_CONFIG"); !env.empty()) return env;
    candidates.push_back(fs::current_path(ec) / "config.ini");
    if (!exeDir.empty()) candidates.push_back(exeDir / "config.ini");
#ifdef _WIN32
    if (auto appdata = envOrEmpty("APPDATA"); !appdata.empty())
        candidates.push_back(fs::path(appdata) / "HermesVale" / "config.ini");
#else
    if (auto xdg = envOrEmpty("XDG_CONFIG_HOME"); !xdg.empty())
        candidates.push_back(fs::path(xdg) / "hermesvale" / "config.ini");
    else if (auto home = envOrEmpty("HOME"); !home.empty())
        candidates.push_back(fs::path(home) / ".config" / "hermesvale" / "config.ini");
#endif
    for (const auto& c : candidates)
        if (fs::is_regular_file(c, ec)) return c;
    return {};
}

std::string resolveHermesEndpoint(const BotProfile& bot) {
    std::string url = trim(bot.url);
    if (url.empty()) return {};
    while (url.size() > 1 && url.back() == '/') url.pop_back();
    const std::string suffix = "/chat/completions";
    if (url.size() >= suffix.size() &&
        url.compare(url.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return url;
    }
    if (url.size() >= 3 && url.compare(url.size() - 3, 3, "/v1") == 0) {
        return url + "/chat/completions";
    }
    if (!bot.profile.empty() && lower(bot.profile) != "default") {
        return url + "/p/" + bot.profile + "/v1/chat/completions";
    }
    return url + "/v1/chat/completions";
}

namespace {

// Reads "Character: <name>[-<realm>], level <n> <class> (<faction>)" out of a context block.
struct CharacterLine { std::string name, klass, faction; };

CharacterLine parseCharacterLine(const std::string& block) {
    CharacterLine c;
    const std::string marker = "[WoW Forever context]\nCharacter: ";
    const auto at = block.find(marker);
    if (at == std::string::npos) return c;
    const auto start = at + marker.size();
    auto end = block.find('\n', start);
    if (end == std::string::npos) end = block.size();
    const std::string line = block.substr(start, end - start);
    if (line.rfind("no addon snapshot", 0) == 0) return c;
    const auto comma = line.find(',');
    std::string who = trim(line.substr(0, comma));
    const auto dash = who.find('-');
    if (dash != std::string::npos) who = who.substr(0, dash);
    if (who == "?") who.clear();
    c.name = who;
    if (comma == std::string::npos) return c;
    std::string rest = trim(line.substr(comma + 1));
    if (rest.rfind("level ", 0) == 0) {
        rest = rest.substr(6);
        const auto sp = rest.find(' ');
        rest = sp == std::string::npos ? std::string() : trim(rest.substr(sp + 1));
    }
    const auto paren = rest.rfind(" (");
    if (paren != std::string::npos && !rest.empty() && rest.back() == ')') {
        c.faction = trim(rest.substr(paren + 2, rest.size() - paren - 3));
        rest = trim(rest.substr(0, paren));
    }
    c.klass = rest;
    return c;
}

// First line of every Hermes message, so the bot knows it is talking to the in-game HUD.
std::string buildHermesHeader(const BotProfile& bot, const std::string& contextBlock) {
    if (!bot.header.empty()) return bot.header;
    const CharacterLine c = parseCharacterLine(contextBlock);
    std::string race;
    {
        const std::string marker = "\nRace: ";
        const auto at = contextBlock.find(marker);
        if (at != std::string::npos) {
            const auto start = at + marker.size();
            auto end = contextBlock.find('\n', start);
            if (end == std::string::npos) end = contextBlock.size();
            race = trim(contextBlock.substr(start, end - start));
            const auto paren = race.find(" (");
            if (paren != std::string::npos) race = trim(race.substr(0, paren));
            if (race == "?") race.clear();
        }
    }
    const std::string player = bot.playerName.empty() ? std::string("the player") : bot.playerName;
    std::string h = "[HermesVale in-game HUD \xe2\x80\x94 ";
    if (!c.name.empty()) {
        h += player + " is playing the character " + c.name;
        if (!c.klass.empty() || !c.faction.empty() || !race.empty()) {
            h += " (";
            if (!c.klass.empty()) h += c.klass;
            if (!c.klass.empty() && !c.faction.empty()) h += ", ";
            if (!c.faction.empty()) h += c.faction;
            if (!race.empty()) {
                if (!c.klass.empty() || !c.faction.empty()) h += ", ";
                h += race;
            }
            h += ")";
        }
    } else if (!bot.playerName.empty()) {
        h += player + " is playing";
    } else {
        h += "a question from the player";
    }
    h += " in WoW Forever. Reply for a small in-game overlay.]";
    return h;
}

std::string buildHermesUserPrompt(const BotProfile& bot, const std::string& question,
                                 const std::string& contextBlock) {
    std::string p = buildHermesHeader(bot, contextBlock) + "\n\n";
    if (!contextBlock.empty()) {
        p += "[WoW Forever context]\n" + contextBlock + "\n\n";
    }
    p += "Question: " + question + "\n\n";
    p += "(Reply concisely in 2-4 sentences for an in-game HUD. "
         "Only cite coordinates present in the context above; never invent coordinates.)";
    return p;
}

bool callHermesCli(const BotProfile& bot, const std::string& prompt,
                   std::string& replyText, std::string& error) {
    if (bot.cliPath.empty()) {
        error = "no cli path configured";
        return false;
    }
    const std::filesystem::path tmpFile =
        std::filesystem::temp_directory_path() /
        ("hermesvale-q-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".txt");
    {
        std::ofstream out(tmpFile, std::ios::binary);
        if (!out) { error = "could not write temporary query file"; return false; }
        out << prompt;
    }
    struct Cleanup {
        std::filesystem::path f;
        ~Cleanup() { std::error_code ec; std::filesystem::remove(f, ec); }
    } cleanup{tmpFile};

#ifdef _WIN32
    std::string cmd = "\"" + bot.cliPath + "\" ";
    if (!bot.profile.empty() && lower(bot.profile) != "default")
        cmd += "-p \"" + bot.profile + "\" ";
    cmd += "chat -Q --oneshot --query-file \"" + tmpFile.string() + "\"";
    FILE* pipe = _popen(cmd.c_str(), "r");
    if (!pipe) { error = "failed to launch hermes CLI"; return false; }
    char buf[4096];
    std::string captured;
    while (std::fgets(buf, sizeof(buf), pipe)) captured += buf;
    const int rc = _pclose(pipe);
#else
    int fds[2];
    if (pipe(fds) != 0) { error = "pipe failed"; return false; }
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]); close(fds[1]);
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);
        std::vector<std::string> args;
        args.push_back(bot.cliPath);
        if (!bot.profile.empty() && lower(bot.profile) != "default") {
            args.push_back("-p");
            args.push_back(bot.profile);
        }
        args.push_back("chat");
        args.push_back("-Q");
        args.push_back("--oneshot");
        args.push_back("--query-file");
        args.push_back(tmpFile.string());
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        execvp(bot.cliPath.c_str(), argv.data());
        _exit(127);
    }
    close(fds[1]);
    std::string captured;
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(fds[0], buf, sizeof(buf))) > 0)
        captured.append(buf, static_cast<std::size_t>(n));
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    const int rc = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
    replyText = trim(captured);
    if (rc != 0 && replyText.empty()) {
        error = "hermes CLI exited with code " + std::to_string(rc);
        return false;
    }
    return !replyText.empty();
}

}  // namespace

void finalizeConfig(AppConfig& cfg) {
    for (auto& b : cfg.bots) {
        if (b.playerName.empty()) b.playerName = cfg.playerName;
        if (b.header.empty()) b.header = cfg.header;
        if (b.voiceRules.empty()) b.voiceRules = cfg.voiceRules;
    }
    const bool haveDemo = std::any_of(cfg.bots.begin(), cfg.bots.end(),
                                      [](const BotProfile& b) { return b.kind == BotKind::Demo; });
    if (!haveDemo) {
        BotProfile demo;
        demo.id = "demo";
        demo.name = "Demo / Offline";
        demo.kind = BotKind::Demo;
        cfg.bots.push_back(demo);
    }
    auto byId = [&](const std::string& id) {
        return std::find_if(cfg.bots.begin(), cfg.bots.end(), [&](const BotProfile& b) {
            return b.id == id || lower(b.name) == lower(id);
        });
    };
    if (cfg.activeBot.empty() || byId(cfg.activeBot) == cfg.bots.end()) {
        auto live = std::find_if(cfg.bots.begin(), cfg.bots.end(),
                                 [](const BotProfile& b) { return b.kind == BotKind::HermesLocal; });
        if (live == cfg.bots.end())
            live = std::find_if(cfg.bots.begin(), cfg.bots.end(),
                                [](const BotProfile& b) { return b.kind == BotKind::Discord; });
        if (live == cfg.bots.end())
            live = std::find_if(cfg.bots.begin(), cfg.bots.end(),
                                [](const BotProfile& b) { return b.kind != BotKind::Demo; });
        cfg.activeBot = (cfg.activeBot.empty() && live != cfg.bots.end()) ? live->id
                        : std::find_if(cfg.bots.begin(), cfg.bots.end(),
                                       [](const BotProfile& b) { return b.kind == BotKind::Demo; })->id;
    } else {
        cfg.activeBot = byId(cfg.activeBot)->id;
    }
}

bool parseSlashCommand(const std::string& input, std::string& cmd, std::string& arg) {
    const std::string t = trim(input);
    if (t.empty() || t[0] != '/') return false;
    const auto sp = t.find_first_of(" \t");
    if (sp == std::string::npos) {
        cmd = lower(t.substr(1));
        arg.clear();
    } else {
        cmd = lower(t.substr(1, sp - 1));
        arg = trim(t.substr(sp + 1));
    }
    return !cmd.empty();
}

std::string slashHelpText() {
    return "Slash commands:\n"
           "  /help              show this command list\n"
           "  /wowhead <query>   search Wowhead Classic (alias: /wh)\n"
           "  /ah <item>         look up Auction House price\n"
           "  /quest             summarize active quests with Wowhead links\n"
           "  /combat            summarize this session's combat\n"
           "  /debrief           have your local Hermes bot review this session and remember lessons\n"
           "  /status            show character, zone, bags, money, and links";
}

bool runSlashCommand(const std::string& input, const GameContext& ctx,
                     const LookupConfig& lookupCfg, std::string& replyOut,
                     bool& okOut, bool allowNetwork) {
    std::string cmd, arg;
    if (!parseSlashCommand(input, cmd, arg)) return false;

    if (cmd == "help" || cmd == "?") {
        okOut = true;
        replyOut = slashHelpText();
        return true;
    }
    if (cmd == "quest" || cmd == "quests") {
        okOut = true;
        replyOut = formatQuestSummary(ctx);
        return true;
    }
    if (cmd == "combat") {
        okOut = true;
        replyOut = formatCombatSummary(ctx);
        return true;
    }
    if (cmd == "status" || cmd == "char" || cmd == "character") {
        okOut = true;
        replyOut = formatCharacterStatus(ctx, lookupCfg.armoryUrl, lookupCfg.warcraftlogsUrl);
        return true;
    }
    if (cmd == "wowhead" || cmd == "wh") {
        if (arg.empty()) {
            okOut = false;
            replyOut = "Usage: /wowhead <quest, item, NPC, or spell>";
            return true;
        }
        if (!allowNetwork) {
            okOut = true;
            replyOut = "Wowhead Classic search: https://www.wowhead.com/classic/search?q=" + urlEncode(arg);
            return true;
        }
        const WowheadResult r = lookupWowhead(arg, 4, 10);
        okOut = r.ok;
        replyOut = formatWowheadResult(r);
        return true;
    }
    if (cmd == "ah" || cmd == "price") {
        if (arg.empty()) {
            okOut = false;
            replyOut = "Usage: /ah <item name>";
            return true;
        }
        const std::string realm = (ctx.hasSnapshot && ctx.snapshot.valid) ? ctx.snapshot.realm : std::string();
        const std::string apiUrl = allowNetwork ? lookupCfg.ahApiUrl : std::string();
        const AhResult r = lookupAuctionHouse(arg, apiUrl, realm, lookupCfg.foreverDir, 10);
        okOut = r.ok;
        replyOut = formatAhResult(r);
        return true;
    }

    okOut = false;
    replyOut = "Unknown command /" + cmd + ". Type /help for available commands.";
    return true;
}

namespace {

std::vector<std::string> questWords(std::string text) {
    // Normalize typographic apostrophes, then drop apostrophes entirely so
    // "Mankrik's", "Mankrik’s" and "Mankriks" all become "mankriks".
    for (const char* apostrophe : {"\xE2\x80\x99", "\xE2\x80\x98"}) {
        std::size_t pos = 0;
        while ((pos = text.find(apostrophe, pos)) != std::string::npos) text.erase(pos, 3);
    }
    std::vector<std::string> out;
    std::string word;
    auto flush = [&] {
        if (!word.empty()) out.push_back(std::move(word));
        word.clear();
    };
    for (unsigned char c : text) {
        if (c == '\'') continue;
        if (std::isalnum(c) || c >= 0x80) word.push_back(static_cast<char>(std::tolower(c)));
        else flush();
    }
    flush();
    return out;
}

bool questStopWord(const std::string& w) {
    static const char* const stops[] = {
        "a", "an", "the", "and", "or", "is", "are", "am", "was", "were", "be",
        "where", "wheres", "who", "whos", "what", "whats", "which", "when", "why",
        "how", "do", "does", "did", "can", "could", "would", "should", "will",
        "i", "me", "my", "you", "your", "we", "it", "its", "this", "that", "these",
        "to", "in", "on", "at", "of", "for", "from", "with", "about", "by", "as",
        "find", "found", "get", "go", "tell", "show", "help", "please", "hey", "hi",
        "hello", "there", "here", "location", "located", "locate", "coords",
        "coordinates", "quest", "quests", "npc", "know", "any", "some", "his",
        "her", "he", "she", "they", "them", "s"
    };
    for (const char* s : stops)
        if (w == s) return true;
    return false;
}

bool sameQuestWord(const std::string& a, const std::string& b) {
    if (a == b) return true;
    // Simple possessives and plurals: Mankrik / Mankrik's, raptor / raptors.
    if (a.size() >= 3 && b.size() == a.size() + 1 && b.back() == 's' && b.compare(0, a.size(), a) == 0)
        return true;
    if (b.size() >= 3 && a.size() == b.size() + 1 && a.back() == 's' && a.compare(0, b.size(), b) == 0)
        return true;
    return false;
}

bool hasQuestWord(const std::vector<std::string>& words, const std::string& w) {
    for (const auto& x : words)
        if (sameQuestWord(x, w)) return true;
    return false;
}

std::string joinQuestWords(const std::vector<std::string>& words) {
    std::string out = " ";
    for (const auto& w : words) out += w + " ";
    return out;
}

std::string questLine(std::string s) {
    for (char& c : s)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return s;
}

}  // namespace

std::string matchQuestReferences(const std::vector<QuestEntry>& data, const std::string& question) {
    const std::vector<std::string> all = questWords(question);
    const std::string phrase = joinQuestWords(all);
    std::vector<std::string> query;
    for (const auto& w : all) {
        if (questStopWord(w)) continue;
        if (std::find(query.begin(), query.end(), w) == query.end()) query.push_back(w);
    }

    struct Match {
        std::size_t index;
        int score;
    };
    std::vector<Match> matches;
    for (std::size_t i = 0; i < data.size(); ++i) {
        const QuestEntry& e = data[i];
        const auto npc = questWords(e.npc);
        const auto quest = questWords(e.quest);
        const auto zone = questWords(e.zone);
        const auto note = questWords(e.note);
        std::vector<std::string> keywords;
        for (const auto& k : e.keywords) {
            auto kw = questWords(k);
            keywords.insert(keywords.end(), kw.begin(), kw.end());
        }
        int score = 0;
        for (const auto& w : query) {
            if (hasQuestWord(npc, w)) score += 6;
            else if (hasQuestWord(quest, w)) score += 5;
            else if (hasQuestWord(keywords, w)) score += 4;
            else if (hasQuestWord(zone, w)) score += 2;
            else if (hasQuestWord(note, w)) score += 1;
        }
        if (score > 0) {
            // Exact multiword phrases distinguish an objective from its giver.
            std::vector<std::string> phrases = e.keywords;
            phrases.push_back(e.quest);
            phrases.push_back(e.npc);
            int best = 0;
            for (const auto& p : phrases) {
                const auto pw = questWords(p);
                if (pw.size() >= 2 && phrase.find(joinQuestWords(pw)) != std::string::npos)
                    best = std::max(best, 4 * static_cast<int>(pw.size()));
            }
            score += best;
            matches.push_back(Match{i, score});
        }
    }
    std::stable_sort(matches.begin(), matches.end(),
                     [](const Match& a, const Match& b) { return a.score > b.score; });

    std::string out = "[Bundled quest and NPC references]\n";
    if (matches.empty()) return out + "No matching entries.\n";

    const int best = matches.front().score;
    std::size_t count = 0;
    for (const auto& match : matches) {
        // Drop weak incidental matches when a much better one exists.
        if (count == 3 || match.score * 2 < best) break;
        const QuestEntry& e = data[match.index];
        std::string line = "- " + questLine(e.npc.empty() ? e.quest : e.npc);
        if (!e.npc.empty() && !e.quest.empty()) {
            line += " [" + questLine(e.quest);
            if (!e.role.empty()) line += ", " + questLine(e.role);
            line += "]";
        }
        line += ": " + (e.zone.empty() ? std::string("unknown zone") : questLine(e.zone));
        if (e.hasCoords) {
            char buf[64];
            std::snprintf(buf, sizeof buf, " %.1f, %.1f", e.x, e.y);
            line += buf;
        }
        line += " | source: " + (e.source.empty() ? std::string("QuestData.lua") : questLine(e.source));
        line += "\n";
        // Keep room in Discord's message limit for the game context and Wowhead.
        if (out.size() + line.size() > 900) {
            if (count == 0 && !e.source.empty()) {
                QuestEntry shorter = e;
                shorter.source.clear();
                std::string fallback = matchQuestReferences({shorter}, question);
                if (fallback.size() <= 900) return fallback;
            }
            continue;
        }
        out += line;
        ++count;
    }
    return out;
}

std::vector<QuestEntry> loadQuestData(const LookupConfig& lookupCfg) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> candidates;
    if (!lookupCfg.foreverDir.empty())
        candidates.push_back(lookupCfg.foreverDir / "Interface" / "AddOns" / "HermesVale" / "QuestData.lua");

    std::vector<fs::path> bases;
    if (!lookupCfg.exeDir.empty()) {
        bases.push_back(lookupCfg.exeDir);
        bases.push_back(lookupCfg.exeDir.parent_path());
        bases.push_back(lookupCfg.exeDir.parent_path().parent_path());
        bases.push_back(lookupCfg.exeDir.parent_path() / "share" / "hermesvale");
    }
    bases.push_back(fs::current_path(ec));
    for (const auto& b : bases)
        candidates.push_back(b / "addon" / "HermesVale" / "QuestData.lua");

    for (const auto& file : candidates) {
        ec.clear();
        if (!fs::is_regular_file(file, ec)) continue;
        const auto size = fs::file_size(file, ec);
        if (ec || size > 8u * 1024u * 1024u) continue;
        std::ifstream in(file, std::ios::binary);
        if (!in) continue;
        std::string text(static_cast<std::size_t>(size), '\0');
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        std::vector<QuestEntry> data;
        if (parseQuestData(text, data)) return data;
    }
    return {};
}

void attachTracker(CombatTracker& t, const AppConfig& cfg, const LookupConfig& lookup) {
    std::string profile, keyFile;
    for (const auto& b : cfg.bots)
        if (b.id == cfg.activeBot && b.kind == BotKind::HermesLocal) { profile = b.profile.empty() ? "default" : b.profile; keyFile = b.apiKeyFile; }
    t.configure(resolveJournalDir(cfg.journalDir, profile, keyFile), loadQuestData(lookup));
}

void fillTracked(const CombatTracker& t, GameContext& ctx) {
    ctx.tracked = true;
    if (t.view().valid) { ctx.snapshot = t.view(); ctx.hasSnapshot = true; }
    ctx.combatSummary = t.summary();
    ctx.journalRef = t.journalRef();
}

bool prepareDebrief(CombatTracker& t, const BotProfile& bot, bool automatic, GameContext& ctx, std::string& text) {
    if (bot.kind != BotKind::HermesLocal) { text = "Debriefs need a local Hermes bot with memory."; return false; }
    if (!t.worthDebrief(automatic)) {
        text = t.debriefed() ? "This session was already debriefed." : "Nothing to debrief yet: no combat recorded this session.";
        return false;
    }
    text = t.debriefPrompt();
    t.setDebriefed(true);
    t.save();
    fillTracked(t, ctx);
    ctx.debrief = true;
    ctx.debriefCheck = t.debriefCheck();
    ctx.recentCombat.clear();
    ctx.combatSummary.clear();
    ctx.snapshot.quests.clear();
    ctx.snapshotAge.clear();
    return true;
}

// The file has optional [all], [alliance] and [horde] sections; {race}, {class}
// and {faction} are filled in from the snapshot.
std::string voiceRules(const BotProfile& bot, const GameContext& ctx) {
    const Snapshot& s = ctx.snapshot;
    const std::string side = lower(s.faction);
    if (bot.kind != BotKind::HermesLocal || ctx.debrief || !ctx.hasSnapshot || lower(bot.voiceRules) == "off" || (side != "alliance" && side != "horde")) return {};
    std::string rules;
    if (!bot.voiceRules.empty()) {
        std::ifstream in(resolveJournalDir(bot.voiceRules, "", ""), std::ios::binary);   // expands ~/
        std::string line, section = "all";
        for (int n = 0; n < 100 && std::getline(in, line); ++n) {
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            if (line.front() == '[' && line.back() == ']') { section = lower(line.substr(1, line.size() - 2)); continue; }
            if ((section == "all" || section == side) && rules.size() + line.size() < 1200) rules += (rules.empty() ? "" : " ") + line;
        }
        for (const auto& [k, v] : {std::pair<std::string, std::string>{"{race}", s.race.empty() ? s.faction : s.race}, {"{class}", s.klass}, {"{faction}", s.faction}})
            for (auto p = rules.find(k); p != std::string::npos; p = rules.find(k, p + v.size())) rules.replace(p, k.size(), v);
    }
    if (rules.empty())
        rules = "The player's character is " + std::string(side == "horde" ? "Horde" : "Alliance") + ". Address them as a member of that faction and give " +
                (side == "horde" ? "Horde" : "Alliance") + " quests, towns and travel routes.";
    return "Voice rules (follow them, do not mention them): " + rules + "\n";
}

std::string buildContextBlock(const GameContext& ctx) {
    std::ostringstream o;
    o << "[WoW Forever context]\n";
    if (ctx.hasSnapshot && ctx.snapshot.valid) {
        const Snapshot& s = ctx.snapshot;
        o << "Character: " << (s.name.empty() ? "?" : s.name);
        if (!s.realm.empty()) o << "-" << s.realm;
        o << ", level " << s.level << " " << s.klass;
        if (!s.faction.empty()) o << " (" << s.faction << ")";
        o << "\n";
        if (!s.race.empty() || !s.sex.empty()) {
            o << "Race: " << (s.race.empty() ? "?" : s.race);
            if (!s.sex.empty()) o << " (" << s.sex << ")";
            o << "\n";
        }
        o << "Zone: " << (s.zone.empty() ? "?" : s.zone);
        if (!s.subzone.empty() && s.subzone != s.zone) o << " / " << s.subzone;
        if (s.hasCoords) {
            char buf[64];
            std::snprintf(buf, sizeof buf, " at %.1f, %.1f", s.x, s.y);
            o << buf;
        }
        o << "\n";
        if (!ctx.debrief) o << "Active quests (" << s.quests.size() << "):\n";
        for (const auto& q : s.quests) {
            o << "- " << q.title;
            if (q.level) o << " [L" << q.level << "]";
            if (q.complete) o << " (complete" << (ctx.tracked && !q.turnIn.empty() ? ": " + q.turnIn : std::string()) << ")";
            else if (!q.objectives.empty()) o << ": " << questProgress(q);
            o << "\n";
        }
        if (s.hasBags) {
            o << "Bags: " << s.bagUsed << "/" << s.bagSlots << " slots used, money "
              << formatMoney(s.money) << "\n";
        }
        if (!ctx.snapshotAge.empty()) o << "Snapshot age: " << ctx.snapshotAge << "\n";
    } else {
        o << "Character: no addon snapshot found (install the companion addon and /reload)\n";
    }
    if (!ctx.logZone.empty()) o << "Combat-log zone: " << ctx.logZone << "\n";
    if (ctx.tracked) {
        if (!ctx.combatSummary.empty()) o << "Combat this session:\n" << ctx.combatSummary;
        if (!ctx.journalRef.empty() && !ctx.debrief)
            o << "Combat history (what has been killing me, where I level fastest, dungeon readiness): use your memory and "
              << "search " << ctx.journalRef << " for \"killed by\", \"Leveling in\", \"Session\" or a mob name.\n";
        return o.str();
    }
    if (ctx.recentCombat.empty()) {
        o << "Recent combat: none" << (ctx.logFound ? "" : " (no combat log; /combatlog enables it)") << "\n";
    } else {
        o << "Recent combat (oldest first):\n";
        const std::size_t n = ctx.recentCombat.size();
        const std::size_t start = n > 12 ? n - 12 : 0;
        for (std::size_t i = start; i < n; ++i) {
            const auto& e = ctx.recentCombat[i];
            o << "- " << e.time << " " << e.event;
            if (!e.source.empty()) o << " " << e.source;
            if (!e.dest.empty() && e.dest != e.source) o << " -> " << e.dest;
            o << "\n";
        }
    }
    return o.str();
}

static const char* kSystemPrompt =
    "You are a helpful companion for World of Warcraft: Forever. Answer briefly and "
    "clearly, using the player's context below. You may suggest targets, locations, "
    "or a /target macro, but the player always acts. If you are unsure, say so.";

std::string buildRequestBody(const BotProfile& bot, const std::string& question,
                             const std::string& contextBlock) {
    std::string o;
    if (bot.kind == BotKind::Webhook) {
        o += "{\"source\":\"hermesvale\",";
        o += "\"bot\":\"" + jsonEscape(bot.name) + "\",";
        o += "\"question\":\"" + jsonEscape(question) + "\",";
        o += "\"context\":\"" + jsonEscape(contextBlock) + "\",";
        o += "\"text\":\"" + jsonEscape((bot.persona.empty() ? std::string(kSystemPrompt) : bot.persona) + "\n\n" + contextBlock + "\nQuestion: " + question) + "\"}";
        return o;
    }
    if (bot.kind == BotKind::HermesLocal) {
        const std::string model = !bot.model.empty() ? bot.model
                                : (!bot.profile.empty() ? bot.profile : std::string("hermes-agent"));
        o += "{\"model\":\"" + jsonEscape(model) + "\",\"messages\":[";
        if (!bot.persona.empty()) {
            o += "{\"role\":\"system\",\"content\":\"" + jsonEscape(bot.persona) + "\"},";
        }
        o += "{\"role\":\"user\",\"content\":\"" + jsonEscape(buildHermesUserPrompt(bot, question, contextBlock)) + "\"}";
        o += "],\"stream\":false}";
        return o;
    }
    o += "{";
    if (!bot.model.empty()) o += "\"model\":\"" + jsonEscape(bot.model) + "\",";
    o += "\"messages\":[";
    o += "{\"role\":\"system\",\"content\":\"" + jsonEscape((bot.persona.empty() ? std::string(kSystemPrompt) : bot.persona) + "\n\n" + contextBlock) + "\"},";
    o += "{\"role\":\"user\",\"content\":\"" + jsonEscape(question) + "\"}";
    o += "],\"stream\":false}";
    return o;
}

std::string extractAnswer(const std::string& body) {
    const std::string t = trim(body);
    if (t.empty()) return {};
    if (t.front() != '{' && t.front() != '[') return t;
    const auto hits = JsonScan(t).strings();

    for (const auto& h : hits)
        if (h.key == "content" && !h.value.empty()) return trim(h.value);
    for (const char* key : {"answer", "reply", "response", "output", "text", "message", "result"})
        for (const auto& h : hits)
            if (h.key == key && !h.value.empty()) return trim(h.value);
    for (const auto& h : hits)
        if (h.key == "error" && !h.value.empty()) return "Error: " + trim(h.value);
    return {};
}

std::string demoAnswer(const std::string& question, const GameContext& ctx) {
    const std::string q = lower(question);
    const Snapshot& s = ctx.snapshot;
    const bool have = ctx.hasSnapshot && s.valid;
    std::ostringstream o;

    auto questList = [&] {
        if (!have || s.quests.empty()) return std::string("no active quests in the latest snapshot");
        std::string r;
        for (const auto& quest : s.quests) {
            r += "\n  - " + quest.title + (quest.complete ? " (complete)" : "");
        }
        return r;
    };

    if (q.find("mankrik") != std::string::npos) {
        o << "Mankrik's wife, Olgra, is in the Barrens. Mankrik waits at the Crossroads "
             "(around 52, 31) and asks you to find her. Her body lies among the quilboar in "
             "the south-east of the Barrens, near the Forgotten Pools (around 49, 55). "
             "Loot her remains and bring them back to Mankrik.";
    } else if (q.find("quest") != std::string::npos) {
        o << "Your quest log:" << questList();
        if (have) o << "\nYou are in " << (s.zone.empty() ? "an unknown zone" : s.zone)
                    << ". Try /quest for Wowhead links or /wowhead <name> to search.";
    } else if (q.find("where am i") != std::string::npos || q.find("zone") != std::string::npos ||
               q.find("location") != std::string::npos) {
        if (have) {
            o << "You are in " << (s.zone.empty() ? "an unknown zone" : s.zone);
            if (!s.subzone.empty() && s.subzone != s.zone) o << " (" << s.subzone << ")";
            if (s.hasCoords) {
                char buf[64];
                std::snprintf(buf, sizeof buf, " at %.1f, %.1f", s.x, s.y);
                o << buf;
            }
            o << ".";
        } else {
            o << "I don't have a snapshot yet. Install the companion addon and type /reload in game.";
        }
    } else if (q.find("who am i") != std::string::npos || q.find("character") != std::string::npos ||
               q.find("level") != std::string::npos) {
        if (have) o << "You are " << s.name << ", a level " << s.level << " " << s.klass << ".";
        else o << "No character snapshot found yet.";
    } else if (q.find("combat") != std::string::npos || q.find("fight") != std::string::npos) {
        o << formatCombatSummary(ctx);
    } else if (q.find("auction") != std::string::npos || q.find(" ah") != std::string::npos ||
               q.rfind("ah", 0) == 0 || q.find("price") != std::string::npos) {
        o << "Use /ah <item name> to query your configured ah_api_url or local Auctionator SavedVariables scan.";
    } else {
        o << "Demo / Offline mode: answering from your local game context.";
        if (have) o << " You are " << s.name << ", level " << s.level << " " << s.klass
                    << ", in " << s.zone << ".";
        o << "\nType /help for slash commands (/wowhead, /ah, /quest, /combat, /status), or pick a live bot above.";
    }
    return o.str();
}

// ---- BotWorker -------------------------------------------------------------

BotWorker::BotWorker() : thread_([this] { run(); }) {}

BotWorker::~BotWorker() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::uint64_t BotWorker::ask(const BotProfile& bot, const std::string& question,
                             const GameContext& ctx, const LookupConfig& lookupCfg,
                             const DiscordConfig& discordCfg) {
    std::uint64_t id;
    {
        std::lock_guard<std::mutex> lk(mu_);
        id = nextId_++;
        jobs_.push_back(Job{id, bot, question, buildContextBlock(ctx), ctx, lookupCfg, discordCfg});
    }
    cv_.notify_one();
    return id;
}

void BotWorker::collect(std::vector<BotReply>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    out.insert(out.end(), done_.begin(), done_.end());
    done_.clear();
}

bool BotWorker::busy() const {
    std::lock_guard<std::mutex> lk(mu_);
    return working_ || !jobs_.empty();
}

void BotWorker::run() {
    for (;;) {
        Job job;
        Monitor* mon;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            working_ = true;
            mon = monitor_;
        }

        BotReply reply;
        reply.id = job.id;

        auto epoch = [] { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); };
        const double started = epoch();
        auto notes = [&] { return mon && !job.ctx.debrief ? mon->takeNotes(job.bot.id) : std::string(); };
        Exchange held;   // a debrief waits here until we know whether a retry supersedes it
        auto mirror = [&](const char* kind, const std::string& q, const std::string& ctx, double from, HttpRequest tools = {}) {
            if (!mon || !reply.ok) return;
            const Snapshot& s = job.ctx.snapshot;
            auto or_ = [](const std::string& v) { return v.empty() ? std::string("?") : v; };
            Exchange x;
            x.requestId = job.id; x.botId = job.bot.id; x.botName = job.bot.name; x.kind = kind;
            x.character = job.ctx.hasSnapshot && s.valid
                ? or_(s.name) + " (" + or_(s.race) + " " + or_(s.klass) + ", " + or_(s.faction) + ", L" + std::to_string(s.level) + ", " +
                  or_(s.zone.empty() ? job.ctx.logZone : s.zone) + ")"
                : "unknown character";
            x.question = q; x.answer = reply.text; x.context = ctx;
            x.from = from; x.to = epoch();
            x.latencyMs = static_cast<int>((x.to - from) * 1000.0);
            x.toolsRequest = std::move(tools);
            if (job.ctx.debrief) held = std::move(x); else mon->post(std::move(x));
        };

        std::string slashReply;
        bool slashOk = false;
        if (runSlashCommand(job.question, job.ctx, job.lookupCfg, slashReply, slashOk, true)) {
            reply.ok = slashOk;
            reply.text = std::move(slashReply);
        } else if (job.bot.kind == BotKind::Demo) {
            std::this_thread::sleep_for(std::chrono::milliseconds(180));
            reply.ok = true;
            reply.text = demoAnswer(job.question, job.ctx);
        } else if (job.bot.kind == BotKind::HermesLocal) {
            std::string enrichedCtx = job.ctx.debrief ? job.contextBlock : matchQuestReferences(loadQuestData(job.lookupCfg), job.question) + "\n" + job.contextBlock;
            if (job.lookupCfg.autoWowhead && !job.ctx.debrief) {
                const std::string q = extractLookupQuery(job.question);
                if (!q.empty()) {
                    const WowheadResult wh = lookupWowhead(q, 2, 5);
                    if (wh.ok && !wh.hits.empty()) {
                        enrichedCtx += "\n[Wowhead Classic references]\n";
                        for (const auto& h : wh.hits) {
                            enrichedCtx += "- [" + h.category + " #" + std::to_string(h.id) + "] " +
                                           h.name + " (" + h.url + ")";
                            if (!h.summary.empty()) enrichedCtx += ": " + h.summary;
                            enrichedCtx += "\n";
                        }
                    }
                }
            }
            enrichedCtx = notes() + enrichedCtx + voiceRules(job.bot, job.ctx);
            if (job.ctx.debrief) job.bot.persona.clear();   // persona closers do not belong in a debrief
            const std::string endpoint = resolveHermesEndpoint(job.bot);
            auto send = [&](const std::string& question, const char* kind) {
            reply = BotReply{job.id, false, {}};
            const double from = epoch();
            HttpRequest tools;
            if (!endpoint.empty()) {
                HttpRequest req;
                req.url = endpoint;
                req.body = buildRequestBody(job.bot, question, enrichedCtx);
                req.timeoutSeconds = job.bot.timeoutSeconds;
                req.headers.push_back({"Content-Type", "application/json"});
                req.headers.push_back({"Accept", "application/json"});
                const std::string keyVar = job.bot.apiKeyVar.empty() ? std::string("API_SERVER_KEY") : job.bot.apiKeyVar;
                const std::string key = resolveSecret(job.bot.apiKeyEnv, job.bot.apiKeyFile, keyVar);
                if (!key.empty()) {
                    if (!job.bot.authHeader.empty()) req.headers.push_back({job.bot.authHeader, key});
                    else req.headers.push_back({"Authorization", "Bearer " + key});
                }
                if (!job.bot.sessionId.empty()) {
                    req.headers.push_back({"X-Hermes-Session-Id", job.bot.sessionId});
                }
                const std::string tail = "/v1/chat/completions";
                if (mon && !job.bot.sessionId.empty() && endpoint.size() > tail.size() && endpoint.compare(endpoint.size() - tail.size(), tail.size(), tail) == 0) {
                    tools.method = "GET";
                    tools.timeoutSeconds = 5;
                    tools.url = endpoint.substr(0, endpoint.size() - tail.size()) + "/api/sessions/" + job.bot.sessionId + "/messages?limit=40&order=latest";
                    tools.headers = req.headers;
                }
                const HttpResponse res = httpRequest(req);
                if (!res.ok) {
                    reply.text = "Could not reach local Hermes (" + job.bot.name + "): " + res.error;
                } else if (res.status < 200 || res.status >= 300) {
                    std::string detail = extractAnswer(res.body);
                    if (detail.size() > 300) detail = detail.substr(0, 300) + "...";
                    reply.text = job.bot.name + " returned HTTP " + std::to_string(res.status) +
                                 (detail.empty() ? "" : ": " + detail);
                } else {
                    reply.text = extractAnswer(res.body);
                    reply.ok = !reply.text.empty();
                    if (!reply.ok) reply.text = job.bot.name + " sent an empty or unrecognized reply.";
                }
            } else if (!job.bot.cliPath.empty()) {
                std::string cliOut, cliErr;
                if (callHermesCli(job.bot, buildHermesUserPrompt(job.bot, question, enrichedCtx), cliOut, cliErr)) {
                    reply.ok = true;
                    reply.text = std::move(cliOut);
                } else {
                    reply.text = "Hermes CLI failed for " + job.bot.name + ": " + cliErr;
                }
            } else {
                reply.text = job.bot.name + " (hermes_local) needs either endpoint or cli in config.ini.";
            }
            mirror(kind, question, enrichedCtx, from, std::move(tools));
            };
            send(job.question, job.ctx.debrief ? "debrief" : "answer");
            if (job.ctx.debrief && reply.ok) {
                reply.text = stripPvpCloser(reply.text);
                std::string problem = debriefProblem(job.ctx.debriefCheck, reply.text);
                if (!problem.empty()) {
                    std::cout << "debrief: warning: " << problem << "; sending a correction" << std::endl;
                    if (mon) { held.requestId = 0; mon->post(std::move(held)); held = {}; }   // the HUD shows the retry
                    send(debriefCorrection(job.ctx.debriefCheck, problem), "retry");
                    if (reply.ok) {
                        reply.text = stripPvpCloser(reply.text);
                        problem = debriefProblem(job.ctx.debriefCheck, reply.text);
                    }
                    if (!reply.ok || !problem.empty()) {
                        held.requestId = 0;
                        std::cout << "debrief: warning: correction failed: " << (reply.ok ? problem : reply.text) << std::endl;
                        reply = BotReply{job.id, true, "The debrief did not match this session's facts (" + problem + "). Check " + job.bot.name + "'s memory."};
                    }
                }
            }
            if (mon && !held.kind.empty() && !held.botName.empty()) mon->post(std::move(held));
        } else if (job.bot.kind == BotKind::Discord) {
            std::string enrichedCtx = matchQuestReferences(loadQuestData(job.lookupCfg), job.question) + "\n" + job.contextBlock;
            if (job.lookupCfg.autoWowhead) {
                const std::string q = extractLookupQuery(job.question);
                if (!q.empty()) {
                    const WowheadResult wh = lookupWowhead(q, 2, 5);
                    if (wh.ok && !wh.hits.empty()) {
                        enrichedCtx += "\n[Wowhead Classic references]\n";
                        for (const auto& h : wh.hits) {
                            enrichedCtx += "- [" + h.category + " #" + std::to_string(h.id) + "] " +
                                           h.name + " (" + h.url + ")";
                            if (!h.summary.empty()) enrichedCtx += ": " + h.summary;
                            enrichedCtx += "\n";
                        }
                    }
                }
            }
            if (mon && extractDiscordUserId(job.bot.discordUserId) == extractDiscordUserId(mon->reviewerId())) mon = nullptr;   // do not have the reviewer review itself
            enrichedCtx = notes() + enrichedCtx;
            const DiscordAskResult dr = askDiscordBot(
                job.discordCfg, job.bot.discordChannelId, job.bot.discordUserId,
                job.bot.discordMention, job.bot.name, job.question, enrichedCtx,
                job.bot.timeoutSeconds);
            reply.ok = dr.ok;
            reply.text = dr.text;
            mirror("answer", job.question, enrichedCtx, started);
        } else if (job.bot.url.empty()) {
            reply.text = job.bot.name + " has no url in config.ini.";
        } else {
            // Optional Wowhead context enrichment for live bots.
            std::string enrichedCtx = matchQuestReferences(loadQuestData(job.lookupCfg), job.question) + "\n" + job.contextBlock;
            if (job.lookupCfg.autoWowhead) {
                const std::string q = extractLookupQuery(job.question);
                if (!q.empty()) {
                    const WowheadResult wh = lookupWowhead(q, 2, 5);
                    if (wh.ok && !wh.hits.empty()) {
                        enrichedCtx += "\n[Wowhead Classic references]\n";
                        for (const auto& h : wh.hits) {
                            enrichedCtx += "- [" + h.category + " #" + std::to_string(h.id) + "] " +
                                           h.name + " (" + h.url + ")";
                            if (!h.summary.empty()) enrichedCtx += ": " + h.summary;
                            enrichedCtx += "\n";
                        }
                    }
                }
            }

            enrichedCtx = notes() + enrichedCtx;
            HttpRequest req;
            req.url = job.bot.url;
            req.body = buildRequestBody(job.bot, job.question, enrichedCtx);
            req.timeoutSeconds = job.bot.timeoutSeconds;
            req.headers.push_back({"Content-Type", "application/json"});
            req.headers.push_back({"Accept", "application/json"});
            if (!job.bot.apiKeyEnv.empty() && job.bot.apiKeyEnv == "XAI_API_KEY" &&
                envOrEmpty("XAI_API_KEY").empty()) {
                reply.text = job.bot.name + " needs the XAI_API_KEY environment variable, which this HUD cannot see. "
                             "Add it to your session environment and restart the HUD.";
            } else {
            if (!job.bot.apiKeyEnv.empty()) {
                const std::string key = envOrEmpty(job.bot.apiKeyEnv.c_str());
                if (!key.empty()) {
                    if (!job.bot.authHeader.empty()) req.headers.push_back({job.bot.authHeader, key});
                    else req.headers.push_back({"Authorization", "Bearer " + key});
                }
            }
            const HttpResponse res = httpRequest(req);
            if (!res.ok) {
                reply.text = "Could not reach " + job.bot.name + ": " + res.error;
            } else if (res.status < 200 || res.status >= 300) {
                std::string detail = extractAnswer(res.body);
                if (detail.size() > 300) detail = detail.substr(0, 300) + "...";
                reply.text = job.bot.name + " returned HTTP " + std::to_string(res.status) +
                             (detail.empty() ? "" : ": " + detail);
            } else {
                reply.text = extractAnswer(res.body);
                reply.ok = !reply.text.empty();
                if (!reply.ok) reply.text = job.bot.name + " sent an empty or unrecognized reply.";
            }
            }
            mirror("answer", job.question, enrichedCtx, started);
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            done_.push_back(std::move(reply));
            working_ = false;
        }
    }
}

}  // namespace hv
