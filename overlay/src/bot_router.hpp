#pragma once
// Bot router: config.ini profiles, slash commands, prompt/context building,
// and a background worker that talks to the chosen bot so the HUD never blocks.
//
// Profile kinds:
//   hermes_local  local Hermes Agent gateway API (/p/<profile>/v1/chat/completions) or CLI
//   discord       any Hermes bot that answers mentions in a configured Discord channel
//   openai        any OpenAI-compatible /chat/completions endpoint
//   webhook       a JSON webhook
//   demo          built-in offline answers (no network)

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "combat_insight.hpp"
#include "combat_log.hpp"
#include "discord_client.hpp"
#include "monitor.hpp"
#include "saved_vars.hpp"

namespace hv {

enum class BotKind { Demo, HermesLocal, OpenAI, Webhook, Discord };

struct BotProfile {
    std::string id;            // section suffix, e.g. "local"
    std::string name;          // display name in the picker
    BotKind kind = BotKind::Demo;
    std::string url;
    std::string model;
    std::string profile;       // Hermes profile name (for kind = hermes_local)
    std::string apiKeyEnv;     // environment variable holding the key, never the key itself
    std::string apiKeyFile;    // optional file (.env or single-line secret) holding the key
    std::string apiKeyVar;     // optional KEY name inside api_key_file (default API_SERVER_KEY)
    std::string sessionId;     // optional X-Hermes-Session-Id for session continuity
    std::string cliPath;       // optional path to hermes CLI for subprocess fallback
    std::string authHeader;    // default: Authorization: Bearer <key>
    int timeoutSeconds = 60;
    std::string persona;       // system prompt for this bot (persona = ... in config.ini)
    std::string playerName;    // optional name of the human player, used in the HermesVale header
    std::string header;        // optional verbatim header line; overrides the generated one
    std::string voiceRules;    // optional file of per-faction reply rules; "off" disables them
    std::string discordUserId;    // Discord bot user ID (digits) for kind = discord
    std::string discordMention;   // optional explicit mention (<@ID> or <@&ROLE_ID>)
    std::string discordChannelId; // optional per-bot channel override
};

struct AppConfig {
    std::vector<BotProfile> bots;
    std::string activeBot;     // id
    std::string playerName;    // global player_name, copied to bots that don't set their own
    std::string header;        // global header, copied to bots that don't set their own
    std::string voiceRules;
    float opacity = 0.90f;
    float textBrightness = 1.0f;
    std::string wowRoot;
    bool watchMode = false;    // opt-in proactive Watch; off by default
    bool autoWowhead = true;
    bool builtinBots = false;
    std::string ahApiUrl;
    std::string armoryUrl;
    std::string warcraftlogsUrl;
    std::string hudHotkey;     // show/hide hotkey, default Ctrl+Shift+H
    bool dockEnabled = true;   // docked click-through answer box over the in-game panel
    int dockOffsetX = 0;       // pixel nudge for docked answer box
    int dockOffsetY = 0;
    std::string journalDir;       // "" = automatic, "off" = no journal
    bool deathTips = true;        // one local line on why you died, even with Watch off
    bool debrief = true;          // automatic end-of-session debrief for a local Hermes bot
    int debriefIdleMinutes = 20;
    DiscordConfig discord;
    MonitorConfig monitor;
    std::vector<std::string> warnings;
};

struct LookupConfig {
    bool autoWowhead = true;
    std::string ahApiUrl;
    std::string armoryUrl;
    std::string warcraftlogsUrl;
    std::filesystem::path foreverDir;
    std::filesystem::path exeDir;
};

// Parses config text. Supports global "key = value" lines and [bot.<id>]
// sections. Returns false on malformed syntax.
bool parseAppConfig(const std::string& text, AppConfig& out, std::string& error);

// Loads a config file if it exists. Missing file is not an error.
bool loadAppConfig(const std::filesystem::path& file, AppConfig& out, std::string& error);

// Default search order: --config, HV_CONFIG, ./config.ini, next to the
// executable, then the per-user config folder.
std::filesystem::path findConfigFile(const std::string& explicitPath,
                                     const std::filesystem::path& exeDir);

// Ensures a Demo / Offline profile exists and activeBot names a real profile.
void finalizeConfig(AppConfig& cfg);

// Resolves a Hermes gateway base URL + optional profile to its /chat/completions URL.
std::string resolveHermesEndpoint(const BotProfile& bot);

// Everything the overlay knows about the game right now (read-only).
struct GameContext {
    bool hasSnapshot = false;
    Snapshot snapshot;
    std::string snapshotAge;                  // human readable, e.g. "3 min ago"
    bool logFound = false;
    bool logLive = false;
    std::string logZone;
    std::vector<CombatEvent> recentCombat;    // oldest first
    bool tracked = false;                     // the fields below come from a CombatTracker
    bool debrief = false;                     // learning turn: skip lookups
    DebriefCheck debriefCheck;
    std::string combatSummary, journalRef;
    std::vector<Insight> insights;
};

// Parses a slash command like "/wowhead Lost in Battle". Returns true if input
// starts with '/'. cmd is lowercased without the leading '/'.
bool parseSlashCommand(const std::string& input, std::string& cmd, std::string& arg);

// Built-in help text for slash commands.
std::string slashHelpText();

// Executes a slash command (offline for /help, /quest, /combat, /status;
// network or local scan for /wowhead, /wh, /ah). Returns true if handled.
bool runSlashCommand(const std::string& input, const GameContext& ctx,
                     const LookupConfig& lookupCfg, std::string& replyOut,
                     bool& okOut, bool allowNetwork = true);

// Matching quest/NPC entries, formatted as a references block.
std::string matchQuestReferences(const std::vector<QuestEntry>& data, const std::string& question);

// Reads the installed addon's QuestData.lua, falling back to a packaged or
// repository copy found beside the executable or in the current directory.
std::vector<QuestEntry> loadQuestData(const LookupConfig& lookupCfg);

// Reply rules for the snapshot's faction, attached to every local Hermes question.
std::string voiceRules(const BotProfile& bot, const GameContext& ctx);

// Compact, structured context block attached to every question.
std::string buildContextBlock(const GameContext& ctx);

void attachTracker(CombatTracker& t, const AppConfig& cfg, const LookupConfig& lookup);
void fillTracked(const CombatTracker& t, GameContext& ctx);
// Prepares the once-per-session debrief. On false, text says why.
bool prepareDebrief(CombatTracker& t, const BotProfile& bot, bool automatic, GameContext& ctx, std::string& text);

// JSON request body for a profile.
std::string buildRequestBody(const BotProfile& bot, const std::string& question,
                             const std::string& contextBlock);

// Pulls the answer text out of a JSON response (OpenAI choices, or common
// webhook fields such as answer/reply/text/message/content). Falls back to the
// raw body when it is plain text.
std::string extractAnswer(const std::string& body);

// Offline answer used by the Demo / Offline profile.
std::string demoAnswer(const std::string& question, const GameContext& ctx);

struct BotReply {
    std::uint64_t id = 0;
    bool ok = false;
    std::string text;
};

class BotWorker {
public:
    BotWorker();
    ~BotWorker();
    BotWorker(const BotWorker&) = delete;
    BotWorker& operator=(const BotWorker&) = delete;

    // Queues a question or slash command; returns its id. Never blocks.
    std::uint64_t ask(const BotProfile& bot, const std::string& question,
                      const GameContext& ctx, const LookupConfig& lookupCfg = {},
                      const DiscordConfig& discordCfg = {});

    // Moves finished replies into out. Never blocks.
    void collect(std::vector<BotReply>& out);

    bool busy() const;

    // Mirrors finished exchanges to a live reviewer. Set before asking.
    void setMonitor(Monitor* m) { std::lock_guard<std::mutex> lk(mu_); monitor_ = m; }

private:
    struct Job {
        std::uint64_t id;
        BotProfile bot;
        std::string question;
        std::string contextBlock;
        GameContext ctx;
        LookupConfig lookupCfg;
        DiscordConfig discordCfg;
    };
    void run();

    std::thread thread_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    std::vector<BotReply> done_;
    bool stop_ = false;
    bool working_ = false;
    std::uint64_t nextId_ = 1;
    Monitor* monitor_ = nullptr;
};

}  // namespace hv
