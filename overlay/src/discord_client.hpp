#pragma once
// Generic Discord REST backend for HermesVale.
//
// Posts a question (mentioning the chosen bot, tagged with [HV#<id>] and
// grounded with live game + Wowhead context) to a user-configured Discord
// channel and polls for a reply strictly from that bot's Discord user ID.
//
// Works with any bot that answers in a Discord channel.
// No hardcoded guild, channel, or bot IDs.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "http_client.hpp"

namespace hv {

struct DiscordConfig {
    std::string channelId;
    std::string botTokenEnv;      // env var holding Discord bot token
    std::string botTokenFile;     // optional file holding raw token or KEY=VALUE
    std::string botTokenFileKey;  // optional key name in .env file (default: DISCORD_BOT_TOKEN)
    std::string webhookUrlEnv;    // optional env var holding channel webhook URL (for posting)
    std::string webhookUrlFile;   // optional file holding channel webhook URL (for posting)
    int pollIntervalMs = 1200;
    int timeoutSeconds = 90;
    std::string apiBase = "https://discord.com/api/v10";
};

struct DiscordMessage {
    std::string id;
    std::string content;
    std::string authorId;
    std::string authorName;
    bool authorBot = false;
    std::string webhookId;
    std::string referencedMessageId;
};

struct DiscordReplyMatch {
    bool matched = false;
    std::string messageId;
    std::string text;
};

struct DiscordAskResult {
    bool ok = false;
    bool timedOut = false;
    std::string text;
    std::string postedMessageId;
    std::string replyMessageId;
    std::string tag;
    int elapsedMs = 0;
};

using HttpTransport = std::function<HttpResponse(const HttpRequest&)>;

// Reads a secret from an environment variable, or falls back to a local file
// (supporting either a raw single-line value or a KEY=VALUE .env file).
std::string resolveSecret(const std::string& envName,
                          const std::string& filePath,
                          const std::string& fileKey = {});

// Extracts numeric Discord user ID from "12345", "<@12345>", or "<@!12345>".
std::string extractDiscordUserId(const std::string& raw);

// Generates a short 6-hex-character request tag (e.g. "a3f91c").
std::string generateRequestTag(std::uint64_t seq = 0);

// Formats the outgoing Discord message: mention + [HV#<tag>] + question +
// compact grounding context, safely bounded under Discord's 2000-char limit.
std::string formatDiscordQuestion(const std::string& mention,
                                  const std::string& tag,
                                  const std::string& question,
                                  const std::string& contextBlock,
                                  std::size_t maxLen = 1950);

// Parses a Discord REST message array (or single message object).
std::vector<DiscordMessage> parseDiscordMessages(const std::string& jsonBody);

// Extracts top-level "id" from a Discord message JSON object.
std::string parseDiscordMessageId(const std::string& jsonBody);

// Extracts "retry_after" (in seconds) from a Discord HTTP 429 JSON response.
double parseRetryAfterSeconds(const std::string& jsonBody);

// Strips [HV#<tag>] markers from a bot reply for clean HUD display.
std::string stripReplyTag(const std::string& text, const std::string& tag);

// Finds the matching reply strictly from targetBotUserId.
// Ignores messages from any other user/bot, ignores replies referencing a
// different message, and ignores messages carrying a different [HV#...] tag.
DiscordReplyMatch matchDiscordReply(const std::vector<DiscordMessage>& messages,
                                    const std::string& targetBotUserId,
                                    const std::string& postedMessageId,
                                    const std::string& tag);

// Posts the question to Discord and polls until the target bot replies or
// timeoutSeconds elapses. Transport and sleepFn are injectable for unit tests.
DiscordAskResult askDiscordBot(
    const DiscordConfig& cfg,
    const std::string& channelId,
    const std::string& targetBotUserId,
    const std::string& mention,
    const std::string& botName,
    const std::string& question,
    const std::string& contextBlock,
    int timeoutSeconds,
    const std::string& explicitTag = {},
    HttpTransport transport = nullptr,
    std::function<void(int)> sleepMsFn = nullptr);

// Shared with the live reviewer (monitor.cpp).
std::string discordJsonEscape(const std::string& s);
std::string discordError(const HttpResponse& res);
// Tool calls made between two epoch times in a Hermes session transcript
// (GET /api/sessions/<id>/messages). "unknown" when no turn is found there.
std::string parseSessionTools(const std::string& jsonBody, double from, double to);

}  // namespace hv
