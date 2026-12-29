#pragma once
// External WoW Classic / Forever lookups (read-only HTTP & local scan):
//   - Configurable Auction House JSON API + optional local SavedVariables scan
//   - Armory / WarcraftLogs URL templates and character/quest/combat formatters

#include <filesystem>
#include <string>
#include <vector>

#include "bot_router.hpp"
#include "saved_vars.hpp"

namespace hv {

// RFC 3986 percent-encoding for URL query/path segments.
std::string urlEncode(const std::string& s);

// Strips HTML tags and decodes common entities into clean plain text.
std::string stripHtmlAndEntities(const std::string& s);

// ---- Auction House ----------------------------------------------------------

struct AhPrice {
    std::string item;
    std::string realm;
    long long minBuyout = -1;     // copper, -1 if unavailable
    long long marketValue = -1;   // copper, -1 if unavailable
    int quantity = -1;            // -1 if unavailable
    std::string source;           // "api" or "local"
    std::string note;
};

struct AhResult {
    bool ok = false;
    std::string query;
    AhPrice price;
    std::string error;
};

// Parses a JSON AH price response (offline testable).
bool parseAhJson(const std::string& json, const std::string& fallbackItem, AhPrice& out);

// Scans local Auctionator/TSM SavedVariables if present (read-only).
bool lookupLocalAhScan(const std::filesystem::path& foreverDir, const std::string& query, AhPrice& out);

// Looks up an item price via ah_api_url template ({item}, {realm}) or local scan.
AhResult lookupAuctionHouse(const std::string& query, const std::string& ahApiUrlTemplate,
                            const std::string& realm, const std::filesystem::path& foreverDir,
                            int timeoutSec = 10);

std::string formatAhResult(const AhResult& r);

// ---- Armory, Logs & Context Summaries ---------------------------------------

// Substitutes {name}, {realm}, {region} in a URL template.
std::string formatTemplateUrl(const std::string& tmpl, const Snapshot& s,
                              const std::string& region = "us");

std::string formatCharacterStatus(const GameContext& ctx, const std::string& armoryUrl,
                                  const std::string& wclUrl);
std::string formatQuestSummary(const GameContext& ctx);
std::string formatCombatSummary(const GameContext& ctx);

}  // namespace hv
