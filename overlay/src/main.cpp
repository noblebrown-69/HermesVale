#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif
#include <atomic>
#include <mutex>
#include <cctype>

// HermesVale overlay.
//
// A lightweight, semi-transparent, always-on-top HUD for WoW Forever that
// follows the player through read-only sources (the companion addon's
// SavedVariables and the combat log) and routes questions to a chosen bot.
//
// Read-only by design: no memory reading, no injection, no input automation.

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <ctime>

#include "bot_router.hpp"
#include "discord_client.hpp"
#include "combat_log.hpp"
#include "pixel_bridge.hpp"
#include "answers_writer.hpp"
#include "chat_bridge.hpp"
#include "dock.hpp"
#include "hud.hpp"
#include "saved_vars.hpp"
#include "watcher.hpp"
#include "wow_lookup.hpp"
#include "wow_paths.hpp"
#include "hotkey.hpp"
#include "wow_process.hpp"

namespace fs = std::filesystem;

#ifndef HV_VERSION
#define HV_VERSION "0.0.0"
#endif

namespace {

constexpr std::string_view kVersion = HV_VERSION;

void printUsage() {
    std::cout << "HermesVale overlay " << kVersion << "\n\n"
              << "Usage: hermesvale [options]\n\n"
              << "  --version              print the version and exit\n"
              << "  --self-test            run the built-in tests and exit\n"
              << "  --wow-root <dir>       WoW install folder (overrides HV_WOW_ROOT)\n"
              << "  --config <file>        config file to load (overrides HV_CONFIG)\n"
              << "  --demo-state           show built-in sample context and a sample Q&A\n"
              << "  --exit-after <sec>     close the HUD after this many seconds\n"
              << "  --window-pos <x,y>     initial window position\n"
              << "  --install-addon        install companion addon into _forever_/Interface/AddOns\n"
              << "  --force                allow --install-addon to overwrite existing addon files\n"
              << "  --wowhead <query>      run a Wowhead Classic lookup from the CLI and exit\n"
              << "  --bot <id>             bot id/name to use with --ask\n"
              << "  --context              print the context block a question would carry and exit\n"
              << "  --replay               replay the whole newest combat log into the journal and exit\n"
              << "  --ask <question>       ask a configured bot from the CLI and exit\n"
              << "  --watch-wow            start hidden; stay resident and follow the WoW process\n"
              << "                         (show/hide with " << hv::kDefaultHotkey << " or --toggle)\n"
              << "  --toggle               ask the running HUD to show or hide, then exit\n"
              << "  --hotkey <combo>       show/hide hotkey (default " << hv::kDefaultHotkey << ")\n"
              << "  --help                 show this help\n";
}

fs::path makeTempDir(const std::string& tag) {
    std::error_code ec;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path p = fs::temp_directory_path(ec) / ("bgm-selftest-" + tag + "-" + std::to_string(stamp));
    fs::create_directories(p, ec);
    return p;
}

void appendFile(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::app | std::ios::binary);
    out << text;
}

void writeFile(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::trunc | std::ios::binary);
    out << text;
}


fs::path findAddonSource(const fs::path& exeDir) {
    std::error_code ec;
    const std::vector<fs::path> bases = {
        fs::current_path(ec),
        exeDir,
        exeDir.parent_path(),
        exeDir.parent_path().parent_path(),
        exeDir.parent_path() / "share" / "hermesvale",
    };
    for (const auto& base : bases) {
        if (base.empty()) continue;
        const fs::path cand = base / "addon" / "HermesVale";
        if (fs::is_regular_file(cand / "HermesVale.toc", ec) &&
            fs::is_regular_file(cand / "HermesVale.lua", ec)) {
            return cand;
        }
    }
    return {};
}

bool installAddon(const std::string& wowRoot, const fs::path& exeDir, bool force,
                  std::string& message, const fs::path& explicitAddonSrc = {}) {
    std::error_code ec;
    const hv::Discovery d = hv::discover(wowRoot);
    fs::path foreverDir = d.foreverDir;
    if (foreverDir.empty() && !wowRoot.empty()) {
        const fs::path p(wowRoot);
        if (fs::is_directory(p / "_forever_", ec)) foreverDir = p / "_forever_";
        else if (fs::is_directory(p / "Interface", ec) || p.filename() == "_forever_") foreverDir = p;
    }
    if (foreverDir.empty()) {
        message = "Could not locate WoW _forever_ folder. Pass --wow-root <dir> or set HV_WOW_ROOT.";
        return false;
    }

    const fs::path srcDir = explicitAddonSrc.empty() ? findAddonSource(exeDir) : explicitAddonSrc;
    if (srcDir.empty()) {
        message = "Could not locate addon/HermesVale source files (.toc and .lua).";
        return false;
    }

    const fs::path destDir = foreverDir / "Interface" / "AddOns" / "HermesVale";
    const fs::path tocSrc = srcDir / "HermesVale.toc";
    const fs::path luaSrc = srcDir / "HermesVale.lua";
    const fs::path tocDst = destDir / "HermesVale.toc";
    const fs::path luaDst = destDir / "HermesVale.lua";

    // Every regular file in the addon folder (the .toc, the Lua files, and any
    // bundled data or icon) is installed, so new files need no installer change.
    std::vector<fs::path> addonFiles;
    ec.clear();  // an earlier probe of a missing path may have set ec
    for (const auto& entry : fs::directory_iterator(srcDir, ec)) {
        if (entry.is_regular_file(ec)) addonFiles.push_back(entry.path());
    }
    std::sort(addonFiles.begin(), addonFiles.end());

    bool anyExists = fs::exists(tocDst, ec) || fs::exists(luaDst, ec);
    for (const auto& f : addonFiles)
        if (fs::exists(destDir / f.filename(), ec)) anyExists = true;
    if (!force && anyExists) {
        message = "Addon already exists at " + destDir.string() + " (pass --force to overwrite).";
        return false;
    }

    fs::create_directories(destDir, ec);
    if (ec) {
        message = "Failed to create " + destDir.string() + ": " + ec.message();
        return false;
    }
    const auto opts = force ? fs::copy_options::overwrite_existing : fs::copy_options::none;
    (void)tocSrc;
    (void)luaSrc;
    for (const auto& f : addonFiles) {
        // Preserve existing Answers.lua on --force so stored answers survive upgrades.
        if (f.filename() == "Answers.lua" && fs::exists(destDir / "Answers.lua", ec)) continue;
        fs::copy_file(f, destDir / f.filename(), opts, ec);
        if (ec) {
            message = "Failed to copy " + f.filename().string() + ": " + ec.message();
            return false;
        }
    }

    // Sync configured bot names from config.ini into BotList.lua so in-game
    // right-click cycling and /hv bot match the user's HUD picker.
    if (explicitAddonSrc.empty()) {
        const fs::path cfgPath = hv::findConfigFile("", exeDir);
        hv::AppConfig cfg;
        std::string cfgErr;
        if (!cfgPath.empty() && hv::loadAppConfig(cfgPath, cfg, cfgErr)) {
            hv::finalizeConfig(cfg);
            std::vector<hv::BotProfile> ordered;
            for (const auto& b : cfg.bots) {
                if (b.id == cfg.activeBot && b.kind != hv::BotKind::Demo) ordered.push_back(b);
            }
            for (const auto& b : cfg.bots) {
                if (b.id != cfg.activeBot && b.kind != hv::BotKind::Demo) ordered.push_back(b);
            }
            if (!ordered.empty()) {
                auto luaEsc = [](const std::string& s) {
                    std::string o;
                    for (char c : s) {
                        if (c == '\\' || c == '"') o.push_back('\\');
                        if (c != '\n' && c != '\r') o.push_back(c);
                    }
                    return o;
                };
                std::ostringstream bl;
                bl << "-- Generated from config.ini by hermesvale --install-addon.\n";
                bl << "HermesValeBots = {\n";
                for (const auto& b : ordered) {
                    bl << "    { id = \"" << luaEsc(b.id) << "\", name = \"" << luaEsc(b.name) << "\" },\n";
                }
                bl << "}\n";
                writeFile(destDir / "BotList.lua", bl.str());
            }
        }
    }

    message = "Installed HermesVale addon to " + destDir.string();
    return true;
}

// Loopback-only HTTP server used by the question-routing self-tests.
class TestHttpServer {
public:
#if defined(_WIN32)
    using Socket = SOCKET;
#else
    using Socket = int;
#endif

    TestHttpServer() {
#if defined(_WIN32)
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
        winsock_ = true;
#endif
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (!valid(listener_)) return;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 ||
            ::listen(listener_, 8) != 0)
            return;
#if defined(_WIN32)
        int len = sizeof addr;
#else
        socklen_t len = sizeof addr;
#endif
        if (::getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return;
        port_ = ntohs(addr.sin_port);
        thread_ = std::thread([this] { run(); });
    }

    ~TestHttpServer() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (valid(listener_)) closeSocket(listener_);
#if defined(_WIN32)
        if (winsock_) WSACleanup();
#endif
    }
    TestHttpServer(const TestHttpServer&) = delete;
    TestHttpServer& operator=(const TestHttpServer&) = delete;

    bool ok() const { return port_ != 0; }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port_); }
    std::string posted() {
        std::lock_guard<std::mutex> lk(mu_);
        return posted_;
    }
    void clear() {
        std::lock_guard<std::mutex> lk(mu_);
        posted_.clear();
    }

private:
    Socket listener_ = static_cast<Socket>(-1);
    int port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::mutex mu_;
    std::string posted_;
#if defined(_WIN32)
    bool winsock_ = false;
#endif

    static bool valid(Socket s) { return s != static_cast<Socket>(-1); }
    static void closeSocket(Socket s) {
#if defined(_WIN32)
        ::closesocket(s);
#else
        ::close(s);
#endif
    }

    void run() {
        while (!stop_) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listener_, &set);
            timeval tv{};
            tv.tv_usec = 50000;
            if (::select(static_cast<int>(listener_) + 1, &set, nullptr, nullptr, &tv) <= 0) continue;
            Socket client = ::accept(listener_, nullptr, nullptr);
            if (!valid(client)) continue;
#if defined(_WIN32)
            DWORD timeout = 2000;
            ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
#else
            timeval timeout{};
            timeout.tv_sec = 2;
            ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
#endif
            std::string request;
            char buf[4096];
            std::size_t headerEnd = std::string::npos;
            std::size_t length = 0;
            while (!stop_) {
                const auto n = ::recv(client, buf, sizeof buf, 0);
                if (n <= 0) break;
                request.append(buf, static_cast<std::size_t>(n));
                if (headerEnd == std::string::npos) {
                    headerEnd = request.find("\r\n\r\n");
                    if (headerEnd != std::string::npos) {
                        std::string headers = request.substr(0, headerEnd);
                        std::transform(headers.begin(), headers.end(), headers.begin(),
                                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        const auto cl = headers.find("content-length:");
                        if (cl != std::string::npos)
                            length = static_cast<std::size_t>(std::strtoul(headers.c_str() + cl + 15, nullptr, 10));
                    }
                }
                if (headerEnd != std::string::npos && request.size() >= headerEnd + 4 + length) break;
                if (request.size() > 1024 * 1024) break;
            }
            std::string body;
            if (request.rfind("POST ", 0) == 0) {
                if (headerEnd != std::string::npos) {
                    std::lock_guard<std::mutex> lk(mu_);
                    posted_ += request.substr(headerEnd + 4);
                }
                body = "{\"id\":\"700\",\"content\":\"Found it.\",\"choices\":[{\"message\":{\"content\":\"Found it.\"}}]}";
            } else {
                body = "[{\"id\":\"702\",\"content\":\"Found it.\",\"author\":{\"id\":\"200\",\"bot\":true}}]";
            }
            const std::string response =
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
#if defined(_WIN32)
            ::send(client, response.data(), static_cast<int>(response.size()), 0);
#else
            ::send(client, response.data(), response.size(), MSG_NOSIGNAL);
#endif
            closeSocket(client);
        }
    }
};

int selfTest(const std::string& wowRoot, const std::string& configPath, const fs::path& exeDir) {
    int failures = 0;
    int checks = 0;
    auto check = [&](bool ok, const std::string& what) {
        ++checks;
        std::cout << (ok ? "[ok]   " : "[fail] ") << what << "\n";
        failures += !ok;
    };
    std::cout << "HermesVale self-test " << kVersion << "\n";

    // 1. Config parser: flat keys, malformed lines, multi-bot profiles.
    {
        std::istringstream good("# comment\nbot = local\nopacity=0.85\n\n");
        hv::AppConfig c;
        std::string err;
        check(hv::parseAppConfig(good.str(), c, err) && c.activeBot == "local" &&
                  std::fabs(c.opacity - 0.85f) < 0.001f,
              "config parser reads key = value");

        std::istringstream bad("bot local\n");
        hv::AppConfig c2;
        std::string err2;
        check(!hv::parseAppConfig(bad.str(), c2, err2), "config parser rejects malformed lines");

        const std::string multi =
            "# HermesVale\n"
            "opacity = 80\n"
            "active_bot = grok\n"
            "\n"
            "[bot.local]\n"
            "name = Local Test\n"
            "kind = openai\n"
            "url = http://127.0.0.1:11434/v1/chat/completions\n"
            "model = test-model\n"
            "\n"
            "[bot.grok]\n"
            "name = \"Grok Bot\"\n"
            "kind = webhook\n"
            "url = https://example.invalid/hook\n"
            "api_key_env = BGM_GROK_WEBHOOK_KEY\n"
            "timeout = 30\n";
        hv::AppConfig c3;
        std::string err3;
        const bool parsed = hv::parseAppConfig(multi, c3, err3);
        hv::finalizeConfig(c3);
        const auto find = [&](const std::string& id) -> const hv::BotProfile* {
            for (const auto& b : c3.bots)
                if (b.id == id) return &b;
            return nullptr;
        };
        const hv::BotProfile* local = find("local");
        const hv::BotProfile* grok = find("grok");
        check(parsed && c3.bots.size() == 3 && find("demo") != nullptr && find("local") != nullptr,
              "config parser reads multi-bot profiles and adds Demo / Offline");
        check(local && local->kind == hv::BotKind::OpenAI && local->name == "Local Test" &&
                  local->model == "test-model" && local->url.find("11434") != std::string::npos,
              "openai-compatible profile fields");
        check(grok && grok->kind == hv::BotKind::Webhook && grok->name == "Grok Bot" &&
                  grok->apiKeyEnv == "BGM_GROK_WEBHOOK_KEY" && grok->timeoutSeconds == 30,
              "webhook profile fields (key referenced by env var name only)");
        check(c3.activeBot == "grok" && std::fabs(c3.opacity - 0.80f) < 0.001f,
              "active_bot and opacity (percent) honored");

        hv::AppConfig empty;
        hv::finalizeConfig(empty);
        check(empty.bots.size() == 1 && empty.bots[0].kind == hv::BotKind::Demo && empty.activeBot == "demo",
              "empty config falls back cleanly to Demo / Offline");

        // hermes_local config parsing, endpoint resolution, and request body
        hv::AppConfig hc;
        std::string herr;
        const bool hok = hv::parseAppConfig(
            "[bot.igrushka]\n"
            "name = Igrushka\n"
            "kind = hermes_local\n"
            "endpoint = http://127.0.0.1:8642\n"
            "profile = igrushka\n"
            "api_key_file = /tmp/nonexistent-hermes.env\n"
            "api_key_var = API_SERVER_KEY\n"
            "session_id = hermesvale-igrushka\n"
            "timeout = 90\n",
            hc, herr);
        hv::finalizeConfig(hc);
        check(hok && hc.activeBot == "igrushka" && hc.bots.size() == 2 &&
                  hc.bots[0].kind == hv::BotKind::HermesLocal &&
                  hc.bots[0].profile == "igrushka" &&
                  hc.bots[0].sessionId == "hermesvale-igrushka" &&
                  hv::resolveHermesEndpoint(hc.bots[0]) == "http://127.0.0.1:8642/p/igrushka/v1/chat/completions",
              "hermes_local config parses and resolves /p/<profile>/v1/chat/completions");
        const std::string hbody = hv::buildRequestBody(hc.bots[0], "Where is Mankrik?", "Zone: The Barrens");
        check(hbody.find("\"model\":\"igrushka\"") != std::string::npos &&
                  hbody.find("Zone: The Barrens") != std::string::npos &&
                  hbody.find("Where is Mankrik?") != std::string::npos,
              "hermes_local request body carries model, context, and question");

        // HermesVale header: tells the bot the message comes from the in-game HUD
        {
            const std::string dash = "\xe2\x80\x94";
            const std::string userStart = "\"role\":\"user\",\"content\":\"";
            const auto leads = [&](const std::string& body, const std::string& header) {
                const auto at = body.find(userStart);
                return at != std::string::npos && body.compare(at + userStart.size(), header.size(), header) == 0;
            };
            check(leads(hbody, "[HermesVale in-game HUD " + dash +
                                   " a question from the player in WoW Forever. Reply for a small in-game overlay.]\\n\\n"),
                  "hermes header: generic wording leads the user message when no snapshot or player_name");
            hv::GameContext hc2;
            const hv::SnapshotResult hs = hv::parseSavedVariables(
                "HermesValeDB = {[\"character\"] = {[\"name\"] = \"Tharok\", [\"realm\"] = \"Realm\", "
                "[\"class\"] = \"Warrior\", [\"faction\"] = \"Alliance\", [\"level\"] = 24}}");
            hc2.hasSnapshot = hs.ok;
            hc2.snapshot = hs.snapshot;
            const std::string snapBlock = hv::buildContextBlock(hc2);
            hv::AppConfig pc;
            std::string perr;
            hv::parseAppConfig("player_name = Pat\n[bot.igrushka]\nkind = hermes_local\n", pc, perr);
            hv::finalizeConfig(pc);
            check(pc.playerName == "Pat" && pc.bots[0].playerName == "Pat" &&
                      leads(hv::buildRequestBody(pc.bots[0], "hi", snapBlock),
                            "[HermesVale in-game HUD " + dash + " Pat is playing the character Tharok (Warrior, Alliance) "
                            "in WoW Forever. Reply for a small in-game overlay.]\\n\\n"),
                  "hermes header: global player_name plus character, class, faction from the snapshot");
            check(hv::buildRequestBody(hc.bots[0], "hi", snapBlock).find(
                        dash + " the player is playing the character Tharok (Warrior, Alliance)") != std::string::npos,
                  "hermes header: snapshot without player_name says 'the player'");
            hv::AppConfig oc;
            hv::parseAppConfig("player_name = Pat\nheader = [HermesVale custom]\n[bot.igrushka]\nkind = hermes_local\n"
                               "[bot.other]\nkind = hermes_local\nheader = [HermesVale other]\nplayer_name = Sam\n", oc, perr);
            hv::finalizeConfig(oc);
            check(leads(hv::buildRequestBody(oc.bots[0], "hi", snapBlock), "[HermesVale custom]\\n\\n") &&
                      leads(hv::buildRequestBody(oc.bots[1], "hi", snapBlock), "[HermesVale other]\\n\\n") &&
                      oc.bots[1].playerName == "Sam",
                  "hermes header: custom header overrides, per-bot header wins over global");
            const hv::SnapshotResult rs = hv::parseSavedVariables(
                "HermesValeDB = {[\"character\"] = {[\"name\"] = \"Tharok\", [\"realm\"] = \"Realm\", "
                "[\"class\"] = \"Warrior\", [\"faction\"] = \"Horde\", [\"level\"] = 24, "
                "[\"race\"] = \"Tauren\", [\"raceFile\"] = \"Tauren\", [\"sex\"] = \"male\"}}");
            hv::GameContext rc;
            rc.hasSnapshot = rs.ok;
            rc.snapshot = rs.snapshot;
            const std::string raceBlock = hv::buildContextBlock(rc);
            check(rs.ok && rs.snapshot.race == "Tauren" && rs.snapshot.raceFile == "Tauren" && rs.snapshot.sex == "male",
                  "SavedVariables: character race, raceFile, sex");
            check(raceBlock.find("\nRace: Tauren (male)\n") != std::string::npos,
                  "context block: Race line with sex");
            check(leads(hv::buildRequestBody(pc.bots[0], "hi", raceBlock),
                        "[HermesVale in-game HUD " + dash + " Pat is playing the character Tharok (Warrior, Horde, Tauren) "
                        "in WoW Forever. Reply for a small in-game overlay.]\\n\\n"),
                  "hermes header: race from the snapshot joins class and faction");
            check(snapBlock.find("Race:") == std::string::npos,
                  "context block: no Race line when the addon snapshot has no race");
        }

        // chat-log bridge parser (including BGM coexistence check)
        hv::GameQuestion q;
        check(hv::parseChatLogQuestion("12/28 17:40:01.123  To |Hplayer:Oda|h[Oda]|h: [HV:igrushka] Is this working?", "Oda", q) &&
                  q.question == "Is this working?" && q.bot == "igrushka" && q.outgoing,
              "chat bridge: outgoing self-whisper with [HV:<bot>] tag");
        check(hv::parseChatLogQuestion("12/28 17:40:01.123  To [Oda]: [HV] Where is Mankrik?", "", q) &&
                  q.bot.empty() && q.question == "Where is Mankrik?",
              "chat bridge: bare [HV] tag accepted before snapshot names character");
        check(!hv::parseChatLogQuestion("12/28 17:40:01.500  To |Hplayer:Oda|h[Oda]|h: [BGM:illidan] ignore BGM", "Oda", q),
              "chat bridge: ignores [BGM:...] tags so BlackGrok Mountain coexists cleanly");
        check(!hv::parseChatLogQuestion("12/28 17:40:02.000  |Hplayer:Stranger|h[Stranger]|h whispers: [HV:igrushka] ignore me", "Oda", q),
              "chat bridge: tagged whisper from another player is ignored");
        check(hv::parseChatLogQuestion("12/28 17:40:03.000  |Hchannel:channel:5|h[5. hermes]|h |Hplayer:Oda-Realm|h[Oda-Realm]|h: [HV:igrushka] hello", "Oda", q) &&
                  q.bot == "igrushka" && q.question == "hello",
              "chat bridge: own channel message accepted");
        check(!hv::parseChatLogQuestion("12/28 17:40:03.000  |Hchannel:channel:5|h[5. hermes]|h |Hplayer:Bob|h[Bob]|h: [HV:igrushka] hello", "Oda", q),
              "chat bridge: channel message from another player is ignored");
        check(!hv::parseChatLogQuestion("12/28 17:40:04.000  |Hplayer:Oda|h[Oda]|h says: just chatting", "Oda", q),
              "chat bridge: untagged lines are ignored");
        check(!hv::parseChatLogQuestion("12/28 17:40:05.000  To |Hplayer:Bob|h[Bob]|h: [HV:igrushka] for bob", "Oda", q),
              "chat bridge: whisper to someone else is ignored");
    }

    // 2. Optional config file.
    {
        std::string path = configPath.empty() ? hv::envOrEmpty("HV_CONFIG") : configPath;
        if (path.empty()) {
            std::cout << "[skip] no config file given (--config or HV_CONFIG)\n";
        } else {
            hv::AppConfig c;
            std::string err;
            if (!fs::exists(path)) {
                std::cout << "[fail] cannot open config file: " << path << "\n";
                ++failures;
            } else if (!hv::loadAppConfig(path, c, err)) {
                std::cout << "[fail] config file " << path << ": " << err << "\n";
                ++failures;
            } else {
                std::cout << "[ok]   config file loaded, " << c.bots.size() << " bot profile(s)\n";
            }
            ++checks;
        }
    }

    // 3. SavedVariables snapshot parsing with a realistic fixture.
    {
        const std::string fixture =
            "\n"
            "HermesValeDB = {\n"
            "\t[\"version\"] = \"0.1.0\",\n"
            "\t[\"reason\"] = \"ZONE_CHANGED_NEW_AREA\",\n"
            "\t[\"updated\"] = 1798480200,\n"
            "\t[\"character\"] = {\n"
            "\t\t[\"name\"] = \"Tharok\",\n"
            "\t\t[\"realm\"] = \"Blackrock\",\n"
            "\t\t[\"class\"] = \"Warrior\",\n"
            "\t\t[\"classFile\"] = \"WARRIOR\",\n"
            "\t\t[\"level\"] = 24,\n"
            "\t\t[\"faction\"] = \"Horde\",\n"
            "\t},\n"
            "\t[\"zone\"] = {\n"
            "\t\t[\"name\"] = \"The Barrens\",\n"
            "\t\t[\"subzone\"] = \"The Crossroads\",\n"
            "\t\t[\"mapID\"] = 1413,\n"
            "\t\t[\"x\"] = 51.5,\n"
            "\t\t[\"y\"] = 30.9,\n"
            "\t},\n"
            "\t[\"quests\"] = {\n"
            "\t\t{\n"
            "\t\t\t[\"title\"] = \"Lost in Battle\",\n"
            "\t\t\t[\"questID\"] = 4921,\n"
            "\t\t\t[\"level\"] = 25,\n"
            "\t\t\t[\"complete\"] = false,\n"
            "\t\t}, -- [1]\n"
            "\t\t{\n"
            "\t\t\t[\"title\"] = \"Mankrik's \\\"Wife\\\"\",\n"
            "\t\t\t[\"questID\"] = 4922,\n"
            "\t\t\t[\"level\"] = 20,\n"
            "\t\t\t[\"complete\"] = true,\n"
            "\t\t}, -- [2]\n"
            "\t},\n"
            "\t[\"bags\"] = {\n"
            "\t\t[\"slots\"] = 52,\n"
            "\t\t[\"used\"] = 37,\n"
            "\t\t[\"free\"] = 15,\n"
            "\t\t[\"money\"] = 128436,\n"
            "\t},\n"
            "\t[\"gear\"] = {\n"
            "\t\t[1] = {\n"
            "\t\t\t[\"itemID\"] = 1234,\n"
            "\t\t},\n"
            "\t\t[5] = {\n"
            "\t\t\t[\"itemID\"] = 5678,\n"
            "\t\t},\n"
            "\t},\n"
            "}\n";
        const hv::SnapshotResult r = hv::parseSavedVariables(fixture);
        const hv::Snapshot& s = r.snapshot;
        check(r.ok && s.valid && s.name == "Tharok" && s.realm == "Blackrock" && s.klass == "Warrior" &&
                  s.level == 24 && s.faction == "Horde",
              "SavedVariables: character name, realm, class, level, faction");
        check(r.ok && s.zone == "The Barrens" && s.subzone == "The Crossroads" && s.mapID == 1413 &&
                  s.hasCoords && std::fabs(s.x - 51.5) < 0.001 && std::fabs(s.y - 30.9) < 0.001,
              "SavedVariables: zone, subzone, map, coords");
        check(r.ok && s.quests.size() == 2 && s.quests[0].title == "Lost in Battle" &&
                  s.quests[0].questID == 4921 && !s.quests[0].complete && s.quests[1].complete &&
                  s.quests[1].title == "Mankrik's \"Wife\"",
              "SavedVariables: quest list with completion and escaped quotes");
        check(r.ok && s.hasBags && s.bagSlots == 52 && s.bagUsed == 37 && s.money == 128436 &&
                  hv::formatMoney(s.money) == "12g 84s 36c" && s.gearCount == 2 && s.updated == 1798480200,
              "SavedVariables: bags, money, gear count, timestamp");

        const hv::SnapshotResult bad = hv::parseSavedVariables("HermesValeDB = { [\"a\"] = ");
        check(!bad.ok && !bad.error.empty(), "SavedVariables: truncated file reported, no crash");
        const hv::SnapshotResult none = hv::parseSavedVariables("OtherDB = {}\n");
        check(!none.ok, "SavedVariables: missing HermesValeDB reported");
    }

    // 4. Combat log tailing: append, partial line, truncation, rotation.
    {
        const fs::path dir = makeTempDir("logs");
        const fs::path logs = dir / "Logs";
        fs::create_directories(logs);
        const fs::path a = logs / "WoWCombatLog-010101_000000.txt";
        writeFile(a, "12/28 19:41:02.114  ZONE_CHANGE,1413,\"The Barrens\",0\n");

        hv::CombatLogTail tail(logs);
        std::size_t n = tail.poll();
        check(n == 1 && tail.recent().size() == 1 && tail.zone() == "The Barrens" &&
                  tail.recent().back().event == "ZONE_CHANGE",
              "combat log: opens newest log and reads ZONE_CHANGE");

        appendFile(a, "12/28 19:42:10.910  SWING_DAMAGE,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-1,\"Razormane Scout\",0xa48,0x0,142\n");
        n = tail.poll();
        check(n == 1 && tail.recent().size() == 2 && tail.recent().back().source == "Tharok" &&
                  tail.recent().back().dest == "Razormane Scout" && tail.live(),
              "combat log: tails appended lines (source, dest)");

        appendFile(a, "12/28 19:42:17.645  PARTY_KILL,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-1,\"Razor");
        n = tail.poll();
        const bool heldPartial = n == 0 && tail.recent().size() == 2;
        appendFile(a, "mane Scout\",0xa48,0x0\n");
        n = tail.poll();
        check(heldPartial && n == 1 && tail.recent().back().event == "PARTY_KILL" &&
                  tail.recent().back().dest == "Razormane Scout",
              "combat log: holds a partial line until it is complete");

        writeFile(a, "12/28 20:00:00.000  ZONE_CHANGE,1411,\"Durotar\",0\n");  // truncation
        n = tail.poll();
        check(n == 1 && tail.zone() == "Durotar", "combat log: recovers after truncation");

        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        const fs::path b = logs / "WoWCombatLog-010101_010000.txt";
        writeFile(b, "12/28 21:00:00.000  ZONE_CHANGE,1637,\"Orgrimmar\",0\n"
                     "12/28 21:00:05.000  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-3,\"Scorpid Worker\",0xa48,0x0\n");
        for (int i = 0; i < 6; ++i) tail.poll();
        check(tail.currentFile().filename() == b.filename() && tail.zone() == "Orgrimmar" &&
                  tail.recent().back().dest == "Scorpid Worker",
              "combat log: follows rotation to a newer log file");

        hv::CombatLogTail small(logs, 1);
        small.poll();
        check(small.recent().size() == 1, "combat log: ring buffer respects its capacity");

        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    // 5. Context prompt builder and request bodies.
    {
        hv::GameContext ctx;
        const hv::SnapshotResult r = hv::parseSavedVariables(
            "HermesValeDB = {[\"character\"] = {[\"name\"] = \"Tharok\", [\"class\"] = \"Warrior\", [\"level\"] = 24}, "
            "[\"zone\"] = {[\"name\"] = \"The Barrens\"}, [\"quests\"] = {{[\"title\"] = \"Lost in Battle\"}}}");
        ctx.hasSnapshot = r.ok;
        ctx.snapshot = r.snapshot;
        hv::CombatEvent ev;
        hv::parseCombatLogLine("12/28 19:42:17.645  PARTY_KILL,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-1,\"Razormane Scout\",0xa48,0x0", ev);
        ctx.recentCombat.push_back(ev);
        ctx.logFound = true;
        const std::string block = hv::buildContextBlock(ctx);
        check(block.find("Tharok") != std::string::npos && block.find("level 24 Warrior") != std::string::npos &&
                  block.find("The Barrens") != std::string::npos && block.find("Lost in Battle") != std::string::npos &&
                  block.find("PARTY_KILL") != std::string::npos && block.find("Razormane Scout") != std::string::npos,
              "context block includes character, zone, quests, recent combat");

        hv::BotProfile openai;
        openai.kind = hv::BotKind::OpenAI;
        openai.model = "test-model";
        const std::string body = hv::buildRequestBody(openai, "Where is \"Mankrik's wife\"?\n", block);
        check(body.find("\"model\":\"test-model\"") != std::string::npos &&
                  body.find("\\\"Mankrik's wife\\\"") != std::string::npos &&
                  body.find("\"role\":\"user\"") != std::string::npos,
              "openai request body escapes the question as JSON");

        hv::BotProfile hook;
        hook.kind = hv::BotKind::Webhook;
        hook.name = "Grok Bot";
        const std::string wb = hv::buildRequestBody(hook, "hi", block);
        check(wb.find("\"question\":\"hi\"") != std::string::npos && wb.find("\"context\":") != std::string::npos,
              "webhook request body carries question and context");

        check(hv::extractAnswer("{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"Go to the \\u0042arrens.\"}}]}") ==
                  "Go to the Barrens.",
              "extracts OpenAI chat completion content");
        check(hv::extractAnswer("{\"ok\":true,\"answer\":\"Near the Forgotten Pools\"}") == "Near the Forgotten Pools",
              "extracts webhook answer field");
        check(hv::extractAnswer("plain text reply") == "plain text reply", "accepts plain-text replies");

        const std::string demo = hv::demoAnswer("Hey, where's Mankrik's wife?", ctx);
        check(demo.find("Barrens") != std::string::npos, "demo mode answers offline");
    }

    // 6. WoW Forever folder discovery.
    {
        const fs::path dir = makeTempDir("root");
        fs::create_directories(dir / "_forever_" / "Interface");
        fs::create_directories(dir / "_forever_" / "Logs");
        fs::create_directories(dir / "_forever_" / "WTF" / "Account" / "ACCT" / "SavedVariables");
        writeFile(dir / "_forever_" / "Logs" / "WoWCombatLog.txt", "");
        writeFile(dir / "_forever_" / "Logs" / "CombatLog.txt", "");
        writeFile(dir / "_forever_" / "WTF" / "Account" / "ACCT" / "SavedVariables" / "HermesVale.lua",
                  "HermesValeDB = {}\n");
        const hv::Discovery d = hv::discover(dir.string());
        check(!d.foreverDir.empty() && d.foreverDir.filename() == "_forever_" && d.logs.size() == 1 &&
                  d.snapshots.size() == 1,
              "discovery: finds _forever_ under a WoW root, its logs and snapshots");
        const hv::Discovery d2 = hv::discover((dir / "_forever_").string());
        check(d2.foreverDir == d.foreverDir, "discovery: accepts the _forever_ folder itself");
        std::error_code ec;
        fs::remove_all(dir, ec);

        const hv::Discovery real = hv::discover(wowRoot);
        if (real.foreverDir.empty()) {
            std::cout << "[info] WoW Forever folder not found on this machine; set --wow-root or HV_WOW_ROOT\n";
        } else {
            std::cout << "[ok]   WoW Forever folder found on this machine\n";
            ++checks;
            std::cout << "[info] combat logs: " << real.logs.size()
                      << ", addon snapshots: " << real.snapshots.size() << "\n";
        }
    }


    // 7. Wowhead parsing, URL encoding, HTML stripping, and tooltip parsing (offline).
    {
        check(hv::urlEncode("Mankrik's Wife") == "Mankrik%27s%20Wife", "urlEncode handles spaces and apostrophes");
        check(hv::stripHtmlAndEntities("<b>Find</b> Mankrik&#39;s wife<br />at &lt;Barrens&gt;.") ==
                  "Find Mankrik's wife at <Barrens>.",
              "stripHtmlAndEntities strips tags and decodes entities");

        const std::string whJson = R"JSON({
            "search": "Lost in Battle",
            "results": [
                {"type": 162, "id": 322468, "name": "Some News Post", "typeName": "News Post", "pinDescription": "News"},
                {"type": 5, "id": 4921, "name": "Lost in Battle", "typeName": "Quest", "pinFooterText": "Level: 20", "pinDescription": "Find <b>Mankrik&#39;s</b> wife.<br />Return to Crossroads."},
                {"type": 1, "id": 3432, "name": "Mankrik", "typeName": "NPC", "pinDescription": "Level 15 NPC in The Barrens."}
            ]
        })JSON";
        const auto hits = hv::parseWowheadSuggestions(whJson, 5);
        check(hits.size() == 2 && hits[0].id == 4921 && hits[0].category == "Quest" &&
                  hits[0].url == "https://www.wowhead.com/classic/quest=4921" &&
                  hits[0].summary.find("Mankrik's wife.") != std::string::npos &&
                  hits[1].url == "https://www.wowhead.com/classic/npc=3432",
              "Wowhead suggestions parser filters news and extracts Classic URLs");

        const std::string tip = hv::parseWowheadTooltip(
            R"JSON({"name":"Lost in Battle","tooltip":"<table><tr><td><b>Lost in Battle</b><br />Find Mankrik&#39;s wife</td></tr></table>"})JSON");
        check(tip.find("Find Mankrik's wife") != std::string::npos, "Wowhead tooltip parser strips HTML");
        check(hv::extractLookupQuery("Where is \"Lost in Battle\"?") == "Lost in Battle",
              "extractLookupQuery extracts quoted quest name");
        check(hv::extractLookupQuery("Who drops Whirlwind Axe?") == "Whirlwind Axe",
              "extractLookupQuery extracts trigger query");
    }

    // 8. Auction House JSON & local Auctionator scan parsing.
    {
        hv::AhPrice p;
        const bool ok = hv::parseAhJson(
            R"JSON({"data":{"itemName":"Copper Ore","realm":"Blackrock","minBuyout":345,"marketValue":410,"quantity":42}})JSON",
            "Copper Ore", p);
        check(ok && p.item == "Copper Ore" && p.realm == "Blackrock" && p.minBuyout == 345 &&
                  p.marketValue == 410 && p.quantity == 42,
              "AH JSON parser reads buyout, market value, and quantity");

        hv::AhResult ar;
        ar.ok = true;
        ar.query = "Copper Ore";
        ar.price = p;
        const std::string formatted = hv::formatAhResult(ar);
        check(formatted.find("3s 45c") != std::string::npos && formatted.find("42") != std::string::npos,
              "AH formatter renders gold/silver/copper and quantity");

        const fs::path ahDir = makeTempDir("ah");
        const fs::path svDir = ahDir / "WTF" / "Account" / "DEMO" / "SavedVariables";
        fs::create_directories(svDir);
        writeFile(svDir / "Auctionator.lua",
                  "AUCTIONATOR_PRICE_DATABASE = {\n  [\"Peacebloom\"] = { [\"m\"] = 185 },\n}\n");
        hv::AhPrice localP;
        check(hv::lookupLocalAhScan(ahDir, "peacebloom", localP) && localP.minBuyout == 185 &&
                  localP.source == "local",
              "local Auctionator SavedVariables scan extracts item price");
        std::error_code ec;
        fs::remove_all(ahDir, ec);
    }

    // 9. Proactive GameWatcher delta detection & rate-limiting.
    {
        hv::GameWatcher w(30.0, 200);
        hv::GameContext ctx;
        ctx.hasSnapshot = true;
        ctx.snapshot.valid = true;
        ctx.snapshot.name = "Tharok";
        ctx.snapshot.klass = "Warrior";
        ctx.snapshot.level = 24;
        ctx.snapshot.zone = "The Barrens";
        ctx.snapshot.quests.push_back({"Lost in Battle", 4921, 25, false});

        // Baseline update emits no alerts.
        check(w.update(ctx, 10, 100.0).empty(), "watcher: initial baseline emits no spurious alerts");

        // Trigger zone change, level up, quest completed, quest accepted.
        ctx.snapshot.zone = "Stonetalon Mountains";
        ctx.snapshot.level = 25;
        ctx.snapshot.quests[0].complete = true;
        ctx.snapshot.quests.push_back({"Goblin Invaders", 1062, 19, false});
        const auto a1 = w.update(ctx, 10, 105.0);
        check(a1.size() == 4, "watcher: detects level up, zone change, quest complete, and quest accepted");

        // Rate-limiting: another zone change within cooldown (10s < 30s) is suppressed.
        ctx.snapshot.zone = "Ashenvale";
        const auto a2 = w.update(ctx, 10, 115.0);
        check(a2.empty(), "watcher: rate-limits repeated zone alerts within cooldown");

        // After cooldown (140s - 105s = 35s >= 30s), zone change fires again.
        ctx.snapshot.zone = "The Barrens";
        const auto a3 = w.update(ctx, 10, 140.0);
        check(a3.size() == 1 && a3[0].kind == hv::WatchKind::ZoneChange,
              "watcher: emits alert again once cooldown elapses");

        // Combat log deltas: damage spike, boss encounter, and player death.
        hv::CombatEvent e1, e2, e3;
        hv::parseCombatLogLine(
            "12/28 20:01:00.000  ENCOUNTER_START,663,\"Lucifron\",9,40", e1);
        e1.source = "Lucifron";
        hv::parseCombatLogLine(
            "12/28 20:01:04.000  SWING_DAMAGE,Creature-0-1,\"Lucifron\",0xa48,0x0,Player-1-1,\"Tharok\",0x511,0x0,310,0,1,0,0,0,nil,nil,nil",
            e2);
        hv::parseCombatLogLine(
            "12/28 20:01:05.000  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Player-1-1,\"Tharok\",0x511,0x0",
            e3);
        ctx.recentCombat = {e1, e2, e3};
        const auto a4 = w.update(ctx, 13, 145.0);
        check(a4.size() == 3, "watcher: detects boss encounter, damage spike, and player death");
    }

    // 10. Slash command routing & v0.3 config keys.
    {
        hv::AppConfig cfg;
        std::string err;
        const bool ok = hv::parseAppConfig(
            "watch_mode = false\nauto_wowhead = true\nah_api_url = https://api.example/ah?item={item}\n"
            "armory_url = https://armory.example/{realm}/{name}\n"
            "warcraftlogs_url = https://classic.warcraftlogs.com/character/{region}/{realm}/{name}\n",
            cfg, err);
        hv::AppConfig defaults;
        check(!defaults.watchMode, "config: Watch mode is opt-in and off by default");
        hv::AppConfig enabled;
        std::string err2;
        const bool okOn = hv::parseAppConfig("watch_mode = true\n", enabled, err2);
        check(okOn && enabled.watchMode, "config: watch_mode = true enables Watch mode");
        check(ok && !cfg.watchMode && cfg.autoWowhead && !cfg.ahApiUrl.empty() && !cfg.armoryUrl.empty() &&
                  !cfg.warcraftlogsUrl.empty(),
              "config parser reads v0.3 watch_mode and lookup URL keys");

        hv::GameContext ctx;
        ctx.hasSnapshot = true;
        ctx.snapshot.valid = true;
        ctx.snapshot.name = "Tharok";
        ctx.snapshot.realm = "Blackrock";
        ctx.snapshot.klass = "Warrior";
        ctx.snapshot.level = 24;
        ctx.snapshot.zone = "The Barrens";
        ctx.snapshot.quests.push_back({"Lost in Battle", 4921, 25, false});

        hv::LookupConfig lcfg;
        lcfg.armoryUrl = cfg.armoryUrl;
        lcfg.warcraftlogsUrl = cfg.warcraftlogsUrl;

        std::string rep;
        bool rok = false;
        check(hv::runSlashCommand("/help", ctx, lcfg, rep, rok, false) && rok &&
                  rep.find("/wowhead") != std::string::npos,
              "slash: /help lists commands");
        check(hv::runSlashCommand("/quest", ctx, lcfg, rep, rok, false) && rok &&
                  rep.find("quest=4921") != std::string::npos,
              "slash: /quest includes Wowhead quest link");
        check(hv::runSlashCommand("/status", ctx, lcfg, rep, rok, false) && rok &&
                  rep.find("https://armory.example/Blackrock/Tharok") != std::string::npos,
              "slash: /status expands armory URL template");
        check(hv::runSlashCommand("/wh Lost in Battle", ctx, lcfg, rep, rok, false) && rok &&
                  rep.find("Lost%20in%20Battle") != std::string::npos,
              "slash: /wh routes offline fallback URL");
        check(hv::runSlashCommand("/bogus", ctx, lcfg, rep, rok, false) && !rok,
              "slash: unknown command reports error");
    }

    // 11. --install-addon into a temp WoW root.
    {
        const fs::path tmpRoot = makeTempDir("addon-install");
        const fs::path fakeAddonSrc = tmpRoot / "src_addon";
        const fs::path wowDir = tmpRoot / "WoW";
        fs::create_directories(fakeAddonSrc);
        fs::create_directories(wowDir / "_forever_" / "Interface" / "AddOns" / "OtherAddon");
        writeFile(fakeAddonSrc / "HermesVale.toc", "## Title: HermesVale\n");
        writeFile(fakeAddonSrc / "HermesVale.lua", "-- test addon\n");
        writeFile(wowDir / "_forever_" / "Interface" / "AddOns" / "OtherAddon" / "keep.txt", "untouched");

        std::string msg;
        const bool firstInstall = installAddon(wowDir.string(), exeDir, false, msg, fakeAddonSrc);
        const fs::path installedDir = wowDir / "_forever_" / "Interface" / "AddOns" / "HermesVale";
        check(firstInstall && fs::is_regular_file(installedDir / "HermesVale.toc") &&
                  fs::is_regular_file(installedDir / "HermesVale.lua"),
              "install-addon: copies .toc and .lua into _forever_/Interface/AddOns/HermesVale");

        const bool secondNoForce = installAddon(wowDir.string(), exeDir, false, msg, fakeAddonSrc);
        check(!secondNoForce && msg.find("--force") != std::string::npos,
              "install-addon: refuses to overwrite without --force");

        const bool thirdForce = installAddon(wowDir.string(), exeDir, true, msg, fakeAddonSrc);
        check(thirdForce && fs::is_regular_file(wowDir / "_forever_" / "Interface" / "AddOns" / "OtherAddon" / "keep.txt"),
              "install-addon: overwrites with --force and leaves other addons untouched");

        std::error_code ec;
        fs::remove_all(tmpRoot, ec);
    }

    // 12. Hotkey parsing, WoW process names, and addon data file install.
    {
        hv::HotkeySpec hk;
        std::string err;
        check(hv::parseHotkey("Ctrl+Shift+H", hk, err) && hk.ctrl && hk.shift && !hk.alt && hk.key == 'H' &&
                  hk.display == "Ctrl+Shift+H",
              "hotkey: default Ctrl+Shift+H parses");
        check(std::string(hv::kDefaultHotkey) == "Ctrl+Shift+H", "hotkey: default matches the addon tooltip (Ctrl+Shift+H)");
        check(hv::parseHotkey(" shift + ctrl + h ", hk, err) && hk.display == "Ctrl+Shift+H",
              "hotkey: order, case, and spaces are normalized");
        check(!hv::parseHotkey("G", hk, err), "hotkey: bare key without modifier is rejected");
        check(!hv::parseHotkey("Ctrl+Shift+Foo", hk, err), "hotkey: unknown key name is rejected");
        hv::AppConfig hc;
        std::string herr;
        check(hv::parseAppConfig("hud_hotkey = Alt+Shift+B\n", hc, herr) && hc.hudHotkey == "Alt+Shift+B",
              "config: hud_hotkey is read");

        check(hv::isWowExecutableName("Wow.exe") && hv::isWowExecutableName("C:\\Program Files (x86)\\World of Warcraft\\_forever_\\Wow.exe") &&
                  hv::isWowExecutableName("/games/wow.exe"),
              "watch-wow: recognizes Wow.exe with or without a Windows/Unix path");
        check(!hv::isWowExecutableName("wowup-cf") && !hv::isWowExecutableName("WowUp.exe") &&
                  !hv::isWowExecutableName("hermesvale") && !hv::isWowExecutableName(""),
              "watch-wow: ignores WowUp, launchers, and the overlay itself");

        const fs::path tmpRoot = makeTempDir("addon-data");
        const fs::path fakeAddonSrc = tmpRoot / "src_addon";
        const fs::path wowDir = tmpRoot / "WoW";
        fs::create_directories(fakeAddonSrc);
        fs::create_directories(wowDir / "_forever_" / "Interface" / "AddOns");
        writeFile(fakeAddonSrc / "HermesVale.toc", "## Title: HermesVale\nQuestData.lua\n");
        writeFile(fakeAddonSrc / "HermesVale.lua", "-- test addon\n");
        writeFile(fakeAddonSrc / "QuestData.lua", "HermesValeQuestData = {}\n");
        std::string msg;
        const fs::path installedDir = wowDir / "_forever_" / "Interface" / "AddOns" / "HermesVale";
        check(installAddon(wowDir.string(), exeDir, false, msg, fakeAddonSrc) &&
                  fs::is_regular_file(installedDir / "QuestData.lua"),
              "install-addon: copies bundled QuestData.lua alongside the .toc and .lua");
        std::error_code ec;
        fs::remove_all(tmpRoot, ec);

        // Real addon sources, when reachable from the build or repo.
        const fs::path realSrc = findAddonSource(exeDir);
        if (realSrc.empty()) {
            std::cout << "[skip] addon source folder not found from this working directory\n";
        } else {
            std::ifstream toc(realSrc / "HermesVale.toc");
            std::stringstream ts;
            ts << toc.rdbuf();
            std::ifstream data(realSrc / "QuestData.lua");
            std::stringstream ds;
            ds << data.rdbuf();
            std::ifstream lua(realSrc / "HermesVale.lua");
            std::stringstream ls;
            ls << lua.rdbuf();
            ++checks;
            const bool ok = ts.str().find("QuestData.lua") != std::string::npos &&
                            ds.str().find("Mankrik") != std::string::npos &&
                            ls.str().find(hv::kDefaultHotkey) != std::string::npos &&
                            ls.str().find("/hermesvale") != std::string::npos;
            std::cout << (ok ? "[ok]   " : "[fail] ")
                      << "addon: .toc loads QuestData.lua, data mentions Mankrik, tooltip hotkey matches default, /hermesvale exists\n";
            failures += !ok;
        }
    }


    // Discord backend unit tests (offline, mock transport - zero network).
    {
        const std::string dcfg =
            "default_bot = guide\n"
            "\n"
            "[discord]\n"
            "channel_id = 100000000000000001\n"
            "bot_token_env = HV_TEST_DISCORD_TOKEN\n"
            "poll_interval_ms = 500\n"
            "timeout = 45\n"
            "\n"
            "[bot.guide]\n"
            "name = GuideBot\n"
            "kind = discord\n"
            "discord_user_id = <@200000000000000002>\n"
            "timeout = 30\n"
            "\n"
            "[bot.scout]\n"
            "name = Scout\n"
            "kind = discord\n"
            "mention = <@300000000000000003>\n";
        hv::AppConfig dc;
        std::string derr;
        const bool ok = hv::parseAppConfig(dcfg, dc, derr);
        hv::finalizeConfig(dc);
        const hv::BotProfile* guide = nullptr;
        const hv::BotProfile* scout = nullptr;
        for (const auto& b : dc.bots) {
            if (b.id == "guide") guide = &b;
            if (b.id == "scout") scout = &b;
        }
        check(ok && dc.discord.channelId == "100000000000000001" &&
                  dc.discord.botTokenEnv == "HV_TEST_DISCORD_TOKEN" &&
                  dc.discord.pollIntervalMs == 500 && dc.discord.timeoutSeconds == 45,
              "discord config: parses [discord] section cleanly");
        check(guide && guide->kind == hv::BotKind::Discord &&
                  guide->discordUserId == "200000000000000002" && guide->timeoutSeconds == 30 &&
                  scout && scout->discordUserId == "300000000000000003" && dc.activeBot == "guide",
              "discord config: parses [bot.*] user IDs, mentions, timeouts, and default_bot");

        // Secret file resolution (.env and raw)
        const fs::path tmpSec = makeTempDir("discord-secret");
        writeFile(tmpSec / "bot.env", "# comment\nOTHER=1\nDISCORD_BOT_TOKEN=\"fake-token-123\"\n");
        writeFile(tmpSec / "raw.txt", "raw-token-456\n");
        check(hv::resolveSecret("", (tmpSec / "bot.env").string(), "DISCORD_BOT_TOKEN") == "fake-token-123" &&
                  hv::resolveSecret("", (tmpSec / "raw.txt").string()) == "raw-token-456",
              "discord secret resolver: reads .env KEY=VALUE and raw token files");
        std::error_code ec;
        fs::remove_all(tmpSec, ec);

        // User ID extraction
        check(hv::extractDiscordUserId("12345") == "12345" &&
                  hv::extractDiscordUserId("<@12345>") == "12345" &&
                  hv::extractDiscordUserId("<@!12345>") == "12345" &&
                  hv::extractDiscordUserId("<@&99999>").empty(),
              "discord: extracts numeric user ID from raw or mention forms");

        // Message formatting & length cap
        const std::string formatted = hv::formatDiscordQuestion(
            "<@200000000000000002>", "abc123", "Where is Mankrik's wife?",
            "Zone: The Barrens\nCoords: 51.4, 30.2", 1950);
        check(formatted.find("<@200000000000000002> [HV#abc123] Where is Mankrik's wife?") == 0 &&
                  formatted.find("The Barrens") != std::string::npos &&
                  formatted.size() <= 1950,
              "discord: formats mention + [HV#tag] + question + grounding context");

        const std::string longCtx(3000, 'X');
        const std::string capped = hv::formatDiscordQuestion("<@2>", "abc123", "Short?", longCtx, 400);
        check(capped.size() <= 400 && capped.find("[HV#abc123] Short?") != std::string::npos,
              "discord: truncates long context cleanly within maxLen");

        // Reply parsing and strict matching
        const std::string sampleMsgs =
            "["
            "{\"id\":\"503\",\"content\":\"[HV#abc123] South of Crossroads near 49, 50.\","
            "\"author\":{\"id\":\"200000000000000002\",\"username\":\"GuideBot\",\"bot\":true},"
            "\"message_reference\":{\"message_id\":\"500\"}},"
            "{\"id\":\"502\",\"content\":\"[HV#abc123] Ignore me, wrong bot!\","
            "\"author\":{\"id\":\"999999999999999999\",\"username\":\"OtherBot\",\"bot\":true},"
            "\"message_reference\":{\"message_id\":\"500\"}},"
            "{\"id\":\"501\",\"content\":\"[HV#ffffff] Answer to a different question.\","
            "\"author\":{\"id\":\"200000000000000002\",\"username\":\"GuideBot\",\"bot\":true},"
            "\"message_reference\":{\"message_id\":\"499\"}}"
            "]";
        const auto parsedMsgs = hv::parseDiscordMessages(sampleMsgs);
        check(parsedMsgs.size() == 3 && parsedMsgs[0].authorId == "200000000000000002" &&
                  parsedMsgs[0].referencedMessageId == "500",
              "discord JSON parser: parses message array with author and message_reference");

        const auto match = hv::matchDiscordReply(parsedMsgs, "200000000000000002", "500", "abc123");
        check(match.matched && match.messageId == "503" &&
                  match.text == "South of Crossroads near 49, 50.",
              "discord matcher: picks target bot reply, ignores other bots/tags, strips [HV#tag]");

        // Only bystander replied -> must NOT match
        const std::string onlyOther =
            "[{\"id\":\"502\",\"content\":\"[HV#abc123] Bystander reply\","
            "\"author\":{\"id\":\"999999999999999999\",\"username\":\"Other\",\"bot\":false}}]";
        check(!hv::matchDiscordReply(hv::parseDiscordMessages(onlyOther),
                                      "200000000000000002", "500", "abc123").matched,
              "discord matcher: ignores replies from anyone except the chosen bot");

        // End-to-end mock transport: post -> poll 1 (other user) -> poll 2 (target bot)
        const fs::path tmpTok = makeTempDir("discord-mock");
        writeFile(tmpTok / "tok", "mock-bot-token\n");
        hv::DiscordConfig mockCfg;
        mockCfg.channelId = "100";
        mockCfg.botTokenFile = (tmpTok / "tok").string();
        mockCfg.pollIntervalMs = 300;
        mockCfg.timeoutSeconds = 5;

        int pollCount = 0;
        auto mockTransport = [&](const hv::HttpRequest& req) -> hv::HttpResponse {
            hv::HttpResponse r;
            r.ok = true;
            r.status = 200;
            if (req.method == "POST") {
                r.body = "{\"id\":\"700\"}";
            } else {
                ++pollCount;
                if (pollCount == 1) {
                    r.body = "[{\"id\":\"701\",\"content\":\"chatter\",\"author\":{\"id\":\"888\",\"bot\":true}}]";
                } else {
                    r.body = "[{\"id\":\"702\",\"content\":\"[HV#deadbe] Found it at 49, 50.\","
                             "\"author\":{\"id\":\"200\",\"bot\":true},"
                             "\"message_reference\":{\"message_id\":\"700\"}}]";
                }
            }
            return r;
        };
        const auto askRes = hv::askDiscordBot(
            mockCfg, "", "200", "<@200>", "GuideBot", "Where?", "Zone: Barrens",
            5, "deadbe", mockTransport, [](int) {});
        check(askRes.ok && !askRes.timedOut && askRes.postedMessageId == "700" &&
                  askRes.replyMessageId == "702" && askRes.text == "Found it at 49, 50." && pollCount == 2,
              "discord askDiscordBot: posts question, ignores bystander, returns matched reply");

        // Timeout path
        auto emptyTransport = [](const hv::HttpRequest& req) -> hv::HttpResponse {
            hv::HttpResponse r;
            r.ok = true;
            r.status = 200;
            r.body = (req.method == "POST") ? "{\"id\":\"800\"}" : "[]";
            return r;
        };
        const auto timeoutRes = hv::askDiscordBot(
            mockCfg, "", "200", "<@200>", "GuideBot", "Hello?", "",
            1, "112233", emptyTransport, [](int) {});
        check(!timeoutRes.ok && timeoutRes.timedOut &&
                  timeoutRes.text.find("Timed out") != std::string::npos,
              "discord askDiscordBot: reports timeout cleanly when bot does not reply");

        fs::remove_all(tmpTok, ec);
    }

    // Bundled quest/NPC references attached to bot questions.
    {
        const fs::path src = findAddonSource(exeDir);
        std::string dataText;
        if (!src.empty()) {
            std::ifstream in(src / "QuestData.lua", std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            dataText = ss.str();
        } else {
            dataText = R"lua(HermesValeQuestData = {
                { quest = "Lost in Battle", npc = "Mankrik", role = "giver", zone = "The Barrens",
                  x = 52.0, y = 31.4, keywords = { "mankrik's wife", "wife" },
                  source = "https://www.wowhead.com/classic/npc=3432/mankrik" },
                { quest = "Lost in Battle", npc = "Beaten Corpse (Mankrik's wife)", role = "objective",
                  zone = "The Barrens", x = 49.2, y = 50.4, keywords = { "mankrik", "mankrik's wife", "wife" },
                  source = "https://www.wowhead.com/classic/npc=10668/beaten-corpse" },
                { quest = "A Threat Within", npc = "Deputy Willem", zone = "Elwynn Forest",
                  x = 48.2, y = 42.8, source = "https://www.wowhead.com/classic/npc=823/deputy-willem" },
            })lua";
        }
        std::vector<hv::QuestEntry> data;
        const bool parsed = hv::parseQuestData(dataText, data);
        check(parsed && data.size() >= 3 && (src.empty() || data.size() == 6),
              "quest references: parses the addon's QuestData.lua");

        const std::string wife = hv::matchQuestReferences(data, "Where is Mankrik's wife?");
        const std::string corpse =
            "- Beaten Corpse (Mankrik's wife) [Lost in Battle, objective]: The Barrens 49.2, 50.4"
            " | source: https://www.wowhead.com/classic/npc=10668/beaten-corpse";
        check(wife.find(corpse) != std::string::npos && wife.find(corpse) < wife.find("- Mankrik ["),
              "quest references: Mankrik's wife ranks the Beaten Corpse first with zone, coordinates and source");
        check(hv::matchQuestReferences(data, "where is MANKRIKS WIFE") == wife &&
                  hv::matchQuestReferences(data, "Where is Mankrik\xE2\x80\x99s wife?") == wife,
              "quest references: ignores case and apostrophe variants");
        const std::string deputy = hv::matchQuestReferences(data, "Who is Deputy Willem?");
        check(deputy.find("Deputy Willem") != std::string::npos &&
                  deputy.find("Elwynn Forest 48.2, 42.8") != std::string::npos &&
                  deputy.find("Mankrik") == std::string::npos &&
                  (src.empty() || hv::matchQuestReferences(data, "A Threat Within").find("Marshal McBride") != std::string::npos),
              "quest references: matches NPC names and quest names");
        const std::string unknown = hv::matchQuestReferences(data, "Hello, how are you?");
        check(unknown == "[Bundled quest and NPC references]\nNo matching entries.\n" &&
                  hv::matchQuestReferences(data, "What about Oxenfords?") == unknown,
              "quest references: unmatched questions do not attach unrelated locations");

        std::vector<hv::QuestEntry> custom;
        const bool customOk = hv::parseQuestData(
            "-- QuestData\nHermesValeQuestData = {\n"
            " { npc = 'Captain O\\'Neil', zone = \"Durotar\", x = 0, y = 12.5 },\n}\n", custom);
        check(customOk && custom.size() == 1 &&
                  hv::matchQuestReferences(custom, "captain").find("Durotar 0.0, 12.5") != std::string::npos &&
                  !hv::parseQuestData("HermesValeQuestData = { { npc = ", custom) && custom.empty(),
              "quest references: handles escaped names and malformed data");

        const fs::path tmp = makeTempDir("quest-refs");
        const fs::path forever = tmp / "_forever_";
        const fs::path installed = forever / "Interface" / "AddOns" / "HermesVale";
        const fs::path repo = tmp / "repo";
        fs::create_directories(installed);
        fs::create_directories(repo / "addon" / "HermesVale");
        fs::create_directories(repo / "bin");
        writeFile(repo / "addon" / "HermesVale" / "QuestData.lua", dataText);

        hv::LookupConfig lc;
        lc.autoWowhead = false;
        lc.foreverDir = forever;
        lc.exeDir = repo / "bin";
        check(hv::loadQuestData(lc).size() == data.size(),
              "quest references: falls back to the repository copy beside the executable");
        writeFile(installed / "QuestData.lua",
                  "HermesValeQuestData = { { npc = \"Installed Test NPC\", zone = \"Durotar\", x = 1, y = 2 } }\n");
        const auto installedData = hv::loadQuestData(lc);
        check(installedData.size() == 1 && installedData.front().npc == "Installed Test NPC",
              "quest references: prefers the installed addon's QuestData.lua");
        writeFile(installed / "QuestData.lua", "HermesValeQuestData = {");
        check(hv::loadQuestData(lc).size() == data.size(),
              "quest references: falls back when the installed data is malformed");
        writeFile(installed / "QuestData.lua", dataText);

        hv::GameContext longContext;
        longContext.hasSnapshot = true;
        longContext.snapshot.valid = true;
        for (int i = 0; i < 60; ++i) {
            hv::Quest q;
            q.title = "A long active quest title used to fill the context " + std::to_string(i);
            longContext.snapshot.quests.push_back(q);
        }
        const std::string capped = hv::formatDiscordQuestion(
            "<@200>", "abc123", "Where is Mankrik's wife?", wife + "\n" + hv::buildContextBlock(longContext), 1950);
        check(capped.size() <= 1950 && capped.find(corpse) != std::string::npos,
              "quest references: coordinates survive Discord's message length limit");

        // Send through the real worker to a loopback server, covering Discord,
        // OpenAI-compatible and webhook backends without contacting Discord.
        TestHttpServer server;
        check(server.ok(), "quest references: starts a local mock server");
        if (server.ok()) {
            const std::string token = (tmp / "mock-token").string();
            writeFile(token, "mock-token\n");
            hv::DiscordConfig dc;
            dc.channelId = "100";
            dc.botTokenFile = token;
            dc.pollIntervalMs = 10;
            dc.timeoutSeconds = 5;
            dc.apiBase = server.url();

            const hv::BotKind kinds[] = {hv::BotKind::Discord, hv::BotKind::OpenAI, hv::BotKind::Webhook};
            const char* names[] = {"Discord", "OpenAI-compatible", "webhook"};
            for (std::size_t i = 0; i < 3; ++i) {
                server.clear();
                hv::BotProfile bot;
                bot.id = "mock";
                bot.name = "Mock";
                bot.kind = kinds[i];
                bot.discordUserId = "200";
                bot.url = server.url() + "/answer";
                bot.timeoutSeconds = 5;
                hv::BotWorker worker;
                worker.ask(bot, "Where is Mankrik's wife?", hv::GameContext{}, lc, dc);
                std::vector<hv::BotReply> replies;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
                while (replies.empty() && std::chrono::steady_clock::now() < deadline) {
                    worker.collect(replies);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                const std::string posted = server.posted();
                check(posted.find("[Bundled quest and NPC references]") != std::string::npos &&
                          posted.find("Beaten Corpse") != std::string::npos &&
                          posted.find("49.2, 50.4") != std::string::npos &&
                          posted.find("wowhead.com/classic/npc=10668/beaten-corpse") != std::string::npos,
                      std::string("quest references: worker sends matching locations to ") + names[i]);
            }
        }
        std::error_code ec;
        fs::remove_all(tmp, ec);
    }

    {
        hv::AppConfig only;
        std::string err;
        const bool parsed = hv::parseAppConfig(
            "builtin_bots = false\ndefault_bot = guide\n[bot.guide]\nname = Guide\nkind = discord\ndiscord_user_id = 200\n",
            only, err);
        hv::finalizeConfig(only);
        check(parsed && only.bots.size() == 2 && only.activeBot == "guide" &&
                  only.bots[0].id == "guide" && only.bots[1].kind == hv::BotKind::Demo,
              "config: builtin_bots = false keeps only configured bots and Demo / Offline");
    }


    // v0.2.0: AnswersStore + [HV:...] chat bridge + docked mode geometry & control markers.
    {
        const fs::path tmpDir = fs::temp_directory_path() / "hv-answers-test";
        std::error_code ec;
        fs::remove_all(tmpDir, ec);
        fs::create_directories(tmpDir, ec);
        const fs::path ansFile = tmpDir / "Answers.lua";
        hv::AnswersStore store;
        for (int i = 1; i <= 25; ++i) {
            char tagBuf[16];
            std::snprintf(tagBuf, sizeof(tagBuf), "%06x", i);
            store.add({tagBuf, "igrushka", "Igrushka", "Q" + std::to_string(i), "A\"\\\n" + std::to_string(i), 1700000000 + i});
        }
        std::string aerr;
        check(store.save(ansFile, aerr) && fs::is_regular_file(ansFile) && !fs::exists(tmpDir / "Answers.lua.tmp"),
              "answers writer: atomic rename writes Answers.lua");
        check(store.records().size() == hv::AnswersStore::kMaxAnswers && store.records().front().tag == "000006",
              "answers writer: caps stored answers at 20");
        hv::AnswersStore reloaded;
        reloaded.loadIfPresent(ansFile);
        check(reloaded.records().size() == 20 && reloaded.records().back().botName == "Igrushka",
              "answers writer: round-trips HermesValeAnswers cleanly");
        fs::remove_all(tmpDir, ec);

        hv::NormalizedRect nr;
        check(hv::parseNormalizedRect("1250,2500,3000,4000", nr) && nr.valid, "dock: parses normalized rect");
        const hv::ScreenRect docked = hv::computeDockedRect({100, 40, 1920, 1080}, nr, 12, -8);
        check(docked.x == 100 + 240 + 12 && docked.y == 40 + 270 - 8 && docked.w == 576 && docked.h == 432,
              "dock: maps normalized rect onto WoW client area with nudge");

        hv::GameQuestion dq;
        check(hv::parseChatLogQuestion(
                  "12/28 19:20:00.123  [5. hv7a3f1c] Oda: [HV:igrushka#a1b2c3@1250,2500,3000,4000] Where is Mankrik?",
                  "Oda", dq) &&
                  dq.bot == "igrushka" && dq.tag == "a1b2c3" && dq.dockRect.valid && dq.question == "Where is Mankrik?",
              "dock: chat bridge extracts [HV:bot#tag@x,y,w,h]");

        hv::GameControl ctrl;
        check(hv::parseChatLogControl("12/28 19:20:01.000  [5. hv7a3f1c] Oda: [HV:panel=open@1000,2000,3000,4000]",
                                      "Oda", ctrl) &&
                  ctrl.kind == hv::GameControlKind::PanelOpen && ctrl.dockRect.valid,
              "dock: parses [HV:panel=open@...] control marker");
        check(hv::parseChatLogControl("12/28 19:20:02.000  [5. hv7a3f1c] Oda: [HV:panel=close]", "Oda", ctrl) &&
                  ctrl.kind == hv::GameControlKind::PanelClose,
              "dock: parses [HV:panel=close] control marker");
        check(hv::parseChatLogControl("12/28 19:20:04.000  [5. hv7a3f1c] Oda: [HV:nudge=-15,20]", "Oda", ctrl) &&
                  ctrl.kind == hv::GameControlKind::Nudge && ctrl.nudgeX == -15 && ctrl.nudgeY == 20,
              "dock: parses [HV:nudge=dx,dy] control marker");
        check(!hv::parseChatLogControl("12/28 19:20:05.000  [5. hv7a3f1c] Stranger: [HV:panel=close]", "Oda", ctrl),
              "dock: ignores control marker from another player");

        hv::AppConfig dc;
        std::string derr;
        check(hv::parseAppConfig("dock_enabled = false\ndock_offset_x = -12\ndock_offset_y = 18\n", dc, derr) &&
                  !dc.dockEnabled && dc.dockOffsetX == -12 && dc.dockOffsetY == 18,
              "dock: config parses dock_enabled, dock_offset_x, and dock_offset_y");

        // Exact strings emitted by the addon (lua5.1 tests/addon_harness.lua addon/HermesVale --wire).
        // tests/wire_check.cpp re-checks live output; these pin the same formats in --self-test.
        const std::string hdr = "12/28 19:30:00.000  |Hchannel:channel:5|h[5. hvf5646c39]|h |Hplayer:Tester-TestRealm|h[Tester]|h: ";
        hv::GameQuestion wq;
        check(hv::parseChatLogQuestion(hdr + "[HV:igrushka#068a8c@594,2315,1938,2056] Where is Mankrik?", "Tester", wq) &&
                  wq.bot == "igrushka" && wq.tag == "068a8c" && wq.dockRect.valid &&
                  wq.question == "Where is Mankrik?" && wq.channel == "hvf5646c39",
              "wire: addon [HV:<bot>#<6hex>@x,y,w,h] question parses exactly");
        check(hv::parseChatLogQuestion(hdr + "[HV:demo#51be0a] And now?", "Tester", wq) &&
                  wq.bot == "demo" && wq.tag == "51be0a" && !wq.dockRect.valid && wq.question == "And now?",
              "wire: addon [HV:<bot>#<6hex>] question parses exactly");
        hv::GameControl wc;
        check(hv::parseChatLogControl(hdr + "[HV:panel=open@1375,3056,1938,1815]", "Tester", wc) &&
                  wc.kind == hv::GameControlKind::PanelOpen && wc.dockRect.valid,
              "wire: addon [HV:panel=open@x,y,w,h] marker parses exactly");
        check(hv::parseChatLogControl(hdr + "[HV:panel=close]", "Tester", wc) &&
                  wc.kind == hv::GameControlKind::PanelClose,
              "wire: addon [HV:panel=close] marker parses exactly");
        check(hv::parseChatLogControl(hdr + "[HV:dock=on@1375,3056,1938,1815]", "Tester", wc) &&
                  wc.kind == hv::GameControlKind::DockOn && wc.dockRect.valid &&
                  hv::parseChatLogControl(hdr + "[HV:dock=off]", "Tester", wc) &&
                  wc.kind == hv::GameControlKind::DockOff,
              "wire: addon [HV:dock=on@...] and [HV:dock=off] markers parse exactly");
        check(hv::parseChatLogControl(hdr + "[HV:nudge=-10,14]", "Tester", wc) &&
                  wc.kind == hv::GameControlKind::Nudge && wc.nudgeX == -10 && wc.nudgeY == 14,
              "wire: addon [HV:nudge=dx,dy] marker parses exactly");
    }

    // Pixel bridge: decode the golden cell vector produced by the Lua addon encoder.
    {
        std::vector<std::uint8_t> cells;
        for (const char* cand : {"tests/pixel_golden_cells.txt", "../tests/pixel_golden_cells.txt"}) {
            std::ifstream in(cand);
            if (!in) continue;
            int v;
            while (in >> v) cells.push_back(static_cast<std::uint8_t>(v));
            break;
        }
        if (cells.empty()) {
            std::cout << "[skip] pixel golden vector not found from this working directory\n";
        } else {
            std::vector<std::uint8_t> frame;
            hv::PixelFrame f;
            const bool ok = hv::cellsToFrame(cells, frame) && hv::decodePixelFrame(frame, f) &&
                            f.type == hv::PixelMsgType::Question && f.seq == 7 && f.bot == 2 &&
                            f.payload.size() == 32 && f.payload.substr(8) == "Where is Mankrik's wife?";
            ++checks;
            failures += !ok;
            std::cout << (ok ? "[ok]   " : "[fail] ")
                      << "pixel bridge: Lua golden cell vector decodes to seq 7, bot 2, question text\n";
            hv::PixelFrame g = f;
            const auto re = hv::frameToCells(hv::encodePixelFrame(g));
            ++checks;
            failures += !(re == cells);
            std::cout << ((re == cells) ? "[ok]   " : "[fail] ")
                      << "pixel bridge: C++ encoder reproduces the Lua golden cells\n";
            bool allOk = true;
            for (int pitch : {5, 8, 11}) {
                const int W = 1100;
                const int cols = W / pitch;
                const int rows = static_cast<int>((cells.size() + cols - 1) / cols);
                hv::RgbImage im;
                im.w = W;
                im.h = rows * pitch + 4;
                im.rgb.assign(static_cast<std::size_t>(im.w) * im.h * 3, 40);
                for (std::size_t i = 0; i < cells.size(); ++i) {
                    const int c = static_cast<int>(i) % cols, r = static_cast<int>(i) / cols;
                    for (int y = 0; y < pitch; ++y) for (int x = 0; x < pitch; ++x) {
                        const std::size_t p = (static_cast<std::size_t>(r * pitch + y) * W + c * pitch + x) * 3;
                        im.rgb[p] = (cells[i] & 4) ? 230 : 20;
                        im.rgb[p + 1] = (cells[i] & 2) ? 230 : 20;
                        im.rgb[p + 2] = (cells[i] & 1) ? 230 : 20;
                    }
                }
                hv::PixelFrame d;
                allOk = allOk && hv::decodePixelStrip(im, d) && d.seq == 7 && d.payload == f.payload;
            }
            ++checks;
            failures += !allOk;
            std::cout << (allOk ? "[ok]   " : "[fail] ")
                      << "pixel bridge: strip decodes from rendered pixels at 5, 8 and 11 px pitch\n";
        }
    }

    // Combat insight: decoding, summaries, quests, journal, debrief, tips.
    {
        using namespace hv;
        const std::string me = "Player-1-0A,\"Aldric-Vale-Normal-US\",0x511,0x80000000";
        const std::string none = "0000000000000000,nil,0x80000000,0x80000000";
        auto mob = [](int id, const std::string& n) { return "Creature-0-1-0-1-589-" + std::to_string(id) + ",\"" + n + "\",0x10a48,0x80000000"; };
        auto at = [](int s) { char b[48]; std::snprintf(b, sizeof b, "12/29/2026 20:%02d:%02d.250-7  ", s / 60, s % 60); return std::string(b); };
        auto adv = [](const std::string& g, int hp, int max, int lvl) {
            return g + ",0000000000000000," + std::to_string(hp) + "," + std::to_string(max) + ",552,80,1411,0,0,0,1,66,1000,0,-10138.94,1554.66,1436,4.8887," + std::to_string(lvl) + ",";
        };
        auto has = [](const std::string& h, const std::string& n) { return h.find(n) != std::string::npos; };
        auto parse = [](const std::string& l) { CombatEvent e; parseCombatLogLine(l, e); return e; };
        const std::string meG = "Player-1-0A";

        const std::vector<std::string> classic = {  // classic-era layout, no advanced block
            "5/12 21:14:05.114  ZONE_CHANGE,1,\"The Barrens\",0",
            "5/12 21:14:10.502  SWING_DAMAGE,Player-1-01,\"Tharok-Whitemane\",0x511,0x0,Creature-0-4-1-2-3192-A,\"Razormane Hunter\",0xa48,0x0,142,-1,1,0,0,0,nil,nil,nil",
            "5/12 21:14:12.377  SPELL_DAMAGE,Creature-0-4-1-2-3192-A,\"Razormane Hunter\",0xa48,0x0,Player-1-01,\"Tharok-Whitemane\",0x511,0x0,2589,\"Backstab\",0x1,95,-1,1,0,0,0,1,nil,nil",
            "5/12 21:14:20.646  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-4-1-2-3192-A,\"Razormane Hunter\",0xa48,0x0,0",
            "5/12 21:14:21.000  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-4-1-2-3192-B,\"Plainstrider\",0xa28,0x0,0",
        };
        CombatDetail d = decodeCombatEvent(parse(classic[2]));
        check(d.damage && d.amount == 95 && d.crit && d.spell == "Backstab" && d.maxHp == 0 && d.dstFlags == 0x511, "combat decode: classic-era spell damage");
        CombatTracker old;
        check(old.summary().empty(), "combat summary: empty when idle");
        for (const auto& l : classic) old.feed(parse(l));
        check(old.summary() == "Last fight: Razormane Hunter, 10s, dealt 142, taken 95; biggest hits taken: Backstab 95 crit\nKills this session 1: Razormane Hunter x1\n",
              "combat summary: classic-era fight, credits only mobs you hit");
        GameWatcher legacy;
        GameContext lc;
        lc.hasSnapshot = lc.snapshot.valid = true; lc.snapshot.name = "Tharok";
        legacy.update(lc, 0, 0);
        lc.recentCombat = {parse(classic[1]), parse("5/12 21:15:00.000  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Player-1-01,\"Tharok-Whitemane\",0x511,0x0,0")};
        check(legacy.update(lc, 2, 50).size() == 1, "watcher: matches Name-Realm in the combat log");

        std::vector<std::string> log = {at(0) + "COMBAT_LOG_VERSION,22,ADVANCED_LOG_ENABLED,1,BUILD_VERSION,1.60.1,PROJECT_ID,18", at(0) + "ZONE_CHANGE,0,\"Westfall\",0"};
        auto g = [](int id) { return "Creature-0-1-0-1-589-" + std::to_string(id); };
        auto hit = [&](int s, int id, const std::string& n, int dmg) { log.push_back(at(s) + "SWING_DAMAGE," + me + "," + mob(id, n) + "," + adv(meG, 900, 1000, 19) + std::to_string(dmg) + ",300,-1,1,0,0,0,nil,nil,nil"); };
        auto burn = [&](int s, int id, const std::string& n, int dmg, int hp) { log.push_back(at(s) + "SPELL_DAMAGE," + mob(id, n) + "," + me + ",20793,\"Fireball\",0x4," + adv(meG, hp, 1000, 19) + std::to_string(dmg) + ",300,-1,4,0,0,0,1,nil,nil,ST"); };
        auto kill = [&](int s, int id, const std::string& n) { log.push_back(at(s) + "PARTY_KILL," + me + "," + mob(id, n) + ",0"); log.push_back(at(s) + "UNIT_DIED," + none + "," + mob(id, n) + ",0"); };
        auto die = [&](int s) { log.push_back(at(s) + "UNIT_DIED," + none + "," + me + ",0"); };
        log.push_back(at(5) + "SWING_DAMAGE,Player-1-0B,\"Bystander-X-US\",0x518,0x0," + mob(9, "Coyote") + "," + adv(g(9), 10, 200, 12) + "50,50,-1,1,0,0,0,nil,nil,nil");
        hit(10, 1, "Defias Trapper", 300); burn(15, 1, "Defias Trapper", 100, 800); kill(20, 1, "Defias Trapper");
        hit(100, 2, "Defias Pillager", 200); burn(110, 2, "Defias Pillager", 700, 150); kill(120, 2, "Defias Pillager");
        hit(200, 3, "Defias Pillager", 50); burn(205, 3, "Defias Pillager", 400, 0); die(206);
        hit(400, 4, "Defias Pillager", 60); burn(405, 4, "Defias Pillager", 500, 0); die(406);
        hit(600, 5, "Defias Pillager", 70);
        d = decodeCombatEvent(parse(log[4]));
        check(d.amount == 100 && d.crit && d.hp == 800 && d.maxHp == 1000 && d.level == 19 && d.infoGuid == meG && d.spell == "Fireball", "combat decode: WoW Forever v22 advanced layout");
        const long long t0 = decodeCombatEvent(parse(log[0])).epoch;
        check(t0 == 1798599600, "combat decode: timestamp with UTC offset");

        auto snap = [&](long long when, int have, int xp) {
            return parseSavedVariables("HermesValeDB = {updated=" + std::to_string(when) + ", character={name=\"Aldric\",class=\"Warrior\",level=19,xp=4000,xpMax=10000},"
                "zone={name=\"Westfall\"}, quests={{title=\"The People's Militia\",questID=12,objectives={{text=\"Defias Trapper slain: " + std::to_string(have) + "/15\",type=\"monster\",have=" + std::to_string(have) + ",need=15}}},"
                "{title=\"Patience\",questID=77,turnIn=\"Return to Gryan Stoutmantle.\",objectives={{text=\"0/1 Defias Pillager slain\",type=\"monster\",have=0,need=1}}},"
                "{title=\"Bandanas\",questID=153,objectives={{text=\"Defias Trapper: 0/5\",type=\"item\",have=0,need=5}}}},"
                "xpLedger={Aldric={Westfall={xp=" + std::to_string(xp) + ",secs=" + std::to_string(xp) + "}}}}").snapshot;
        };
        const fs::path dir = makeTempDir("journal") / "knowledge" / "live";
        CombatTracker t;
        t.configure(dir, {});
        t.setNotBefore(t0 - 60);
        t.setSnapshot(snap(t0 - 3600, 5, 1000));
        for (const auto& l : log) t.feed(parse(l));
        t.applyLiveState("S|Aldric|19|4000|10000|Westfall\nX|2000|2000", t0 + 700);
        const std::string sum = t.summary();
        check(has(sum, "Deaths 2, latest killed by Defias Pillager: Fireball 500 crit") && has(sum, "Close calls 1") && has(sum, "15% HP left") &&
              has(sum, "Defias Trapper x1") && has(sum, "XP: 3600/hr, next level in ~1h40m") && !has(sum, "Coyote") && sum.size() <= kCombatSummaryCap && sum == t.summary(),
              "combat summary: deaths, close calls, kills, XP/hr, bounded and deterministic");
        const auto& qs = t.view().quests;
        check(qs.size() == 3 && questProgress(qs[0]) == "6/15 Defias Trapper" && qs[1].complete && qs[1].turnIn == "Return to Gryan Stoutmantle." && questProgress(qs[2]) == "0/5 Defias Trapper",
              "quests: kills advance matching kill objectives only");
        QuestEntry e; e.quest = "Patience"; e.npc = "Ranger"; e.role = "giver"; e.zone = "Westfall";
        Quest bare{"Patience", 77, 1, true};
        const bool noGuess = turnInHint(bare, {e}).empty();
        e.role = "turn-in"; e.hasCoords = true; e.x = 56.3; e.y = 47.5;
        check(noGuess && turnInHint(bare, {e}) == "Turn in to Ranger, Westfall 56.3, 47.5", "quests: turn-in hint only from real data");
        GameContext c;
        fillTracked(t, c);
        c.insights = t.takeInsights();
        const std::string block = buildContextBlock(c);
        check(has(block, "The People's Militia: 6/15 Defias Trapper") && has(block, "Combat this session:") && !has(block, "Recent combat"), "context: carries progress and the summary");
        GameWatcher w;
        const auto tips = w.update(c, 0, 100);
        check(c.insights.size() == 3 && tips.size() == 2 && tips[0].kind == WatchKind::PlayerDeath && has(tips[0].detail, "Fireball 400") && tips[1].kind == WatchKind::Danger && w.update(c, 0, 101).empty(),
              "watcher: death reason and repeat-danger tips, rate-limited");

        t.applyLiveState("S|Aldric|19|4000|10000|Westfall\nQ|12|0|9\nQ|500|0|2|New Hunt|monster|6|2/6 Goretusk slain|1", t0 + 800);
        check(questProgress(t.view().quests[0]) == "9/15 Defias Trapper" && t.view().quests.size() == 4 && questProgress(t.view().quests[3]) == "2/6 Goretusk",
              "quests: live addon counts replace logged deltas");

        check(t.save() && t.journalRef() == "knowledge/live/character-aldric.md" && journalFileName("../x/y") == "character-xy.md", "journal: written under a safe name");
        const std::string j1 = t.journalText();
        check(has(j1, "Death, killed by | Defias Pillager | Westfall") && has(j1, "Leveling in Westfall | 3600 XP/hr") && has(j1, "| 2 deaths | 2 kills") && has(j1, "per fight: ") && !has(j1, "avg ") && has(j1, "start time in UTC"),
              "journal: deaths, XP by zone, sessions, fight averages");
        CombatTracker again;
        again.configure(dir, {});
        again.setNotBefore(t0 - 60);
        again.setSnapshot(snap(t0 + 900, 9, 2000));
        for (const auto& l : log) again.feed(parse(l));
        check(again.deathsBy("Defias Pillager") == 2 && again.journalText() == j1 && questProgress(again.view().quests[0]) == "9/15 Defias Trapper",
              "journal: round-trips and never double counts a replay");

        BotProfile bot; bot.kind = BotKind::HermesLocal;
        std::string prompt; GameContext dc;
        const bool sent = prepareDebrief(t, bot, true, dc, prompt);
        const std::string first = prompt;
        check(sent && dc.debrief && has(first, "memory tool") && has(first, "Killed by Defias Pillager in Westfall") && has(first, "XP/hr: Westfall 3600") &&
              has(first, "Patience finished") && first.size() <= kDebriefCap, "debrief: facts plus instruction to use memory");
        check(!prepareDebrief(t, bot, false, dc, prompt), "debrief: at most one per session");
        CombatTracker later;
        later.configure(dir, {});
        later.setNotBefore(t0 - 60);
        later.setSnapshot(snap(t0 + 900, 9, 2000));
        for (const auto& l : log) later.feed(parse(l));
        check(!later.worthDebrief(false), "debrief: not repeated after a restart");
        BotProfile other; dc = {};
        check(!prepareDebrief(again, other, false, dc, prompt), "debrief: local Hermes bots only");

        log.clear();
        for (int i = 0; i < 150; ++i) {
            const std::string n = "Very Long Named Training Dummy " + std::to_string(i);
            log.push_back(at(1000 + i * 15) + "SWING_DAMAGE," + me + "," + mob(100 + i, n) + ",10,0,1,0,0,0,nil,nil,nil");
            kill(1001 + i * 15, 100 + i, n);
        }
        t.endSession();
        for (const auto& l : log) t.feed(parse(l));
        check(t.summary().size() <= kCombatSummaryCap && t.debriefPrompt().size() <= kDebriefCap && t.journalText().size() <= kJournalCap && t.journalText().size() > 7000,
              "caps hold for summary, debrief and journal");
        AppConfig cfg; std::string err;
        parseAppConfig("journal_dir = off\ndeath_tips = false\ndebrief = false\ndebrief_idle_minutes = 30\n", cfg, err);
        check(AppConfig{}.deathTips && !cfg.deathTips && !cfg.debrief && cfg.debriefIdleMinutes == 30 && resolveJournalDir(cfg.journalDir, "", "").empty() &&
              resolveJournalDir("", "", (dir.parent_path().parent_path() / ".env").string()) == dir, "config: journal, tips and debrief keys");
        PixelFrame pf; pf.type = PixelMsgType::LiveState; pf.seq = 9; pf.payload = "S|A|1|0|0|Z";
        PixelFrame pd; PixelMessage pm; PixelAssembler pa;
        check(decodePixelFrame(encodePixelFrame(pf), pd) && pa.feed(pd, pm) && pm.text == pf.payload, "pixel bridge: live state frame");
        // v0.4.1: kill attribution, debrief checks, live objectives, voice rules.
        const std::vector<std::string> real = {  // lines from a recorded dungeon run, players renamed
            R"(12/29/2026 01:11:38.560-7  ZONE_CHANGE,0,"The Deadmines",0)",
            R"(12/29/2026 01:12:18.520-7  SPELL_DAMAGE,Player-1-0C,"Brenna-Vale-Normal-US",0x512,0x80000000,Creature-0-1-0-1-594-00003368B3,"Defias Henchman",0xa48,0x80000000,20414,"Judgement of Fury",0x2,Creature-0-1-0-1-594-00003368B3,0000000000000000,645,1155,64,0,685,0,0,0,1,0,0,0,-11185.42,1577.84,1415,5.3721,15,510,254,-1,2,0,0,0,1,nil,nil,ST)",
            R"(12/29/2026 01:12:19.073-7  PARTY_KILL,Player-1-0C,"Brenna-Vale-Normal-US",0x512,0x80000000,Creature-0-1-0-1-594-00003368B3,"Defias Henchman",0xa48,0x80000000,0)",
            R"(12/29/2026 01:12:19.073-7  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-1-0-1-594-00003368B3,"Defias Henchman",0xa48,0x80000000,0)",
            R"(12/29/2026 01:12:27.410-7  SPELL_DAMAGE,Player-1-0C,"Brenna-Vale-Normal-US",0x512,0x80000000,Creature-0-1-0-1-1726-0000336809,"Defias Magician",0xa48,0x80000000,20414,"Judgement of Fury",0x2,Creature-0-1-0-1-1726-0000336809,0000000000000000,1023,1281,49,0,367,0,0,0,0,1712,1712,0,-11238.98,1551.49,1415,0.7508,16,258,257,-1,2,0,0,0,nil,nil,nil,ST)",
            R"(12/29/2026 01:12:30.757-7  SWING_DAMAGE,Player-1-0A,"Aldric-Vale-Normal-US",0x511,0x80000000,Creature-0-1-0-1-1726-0000336809,"Defias Magician",0x10a48,0x80000000,Player-1-0A,0000000000000000,1344,1344,584,80,1445,0,0,0,1,131,1000,0,-11240.10,1554.66,1415,3.6137,17,144,84,-1,1,0,0,0,1,nil,nil)",
            R"(12/29/2026 01:12:31.420-7  PARTY_KILL,Player-1-0C,"Brenna-Vale-Normal-US",0x512,0x80000000,Creature-0-1-0-1-1726-0000336809,"Defias Magician",0x10a48,0x80000000,0)",
            R"(12/29/2026 01:12:31.420-7  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-1-0-1-1726-0000336809,"Defias Magician",0x10a48,0x80000000,0)",
            R"(12/29/2026 01:12:34.511-7  SWING_DAMAGE,Player-1-0C,"Brenna-Vale-Normal-US",0x512,0x80000000,Creature-0-1-0-1-1727-0000336827,"Defias Worker",0xa48,0x80000000,Player-1-0C,0000000000000000,4656,4656,990,325,6497,0,0,112,0,2944,3617,0,-11258.33,1564.10,1415,3.7259,61,221,124,-1,1,0,0,0,1,nil,nil)",
            R"(12/29/2026 01:12:34.513-7  PARTY_KILL,Player-1-0C,"Brenna-Vale-Normal-US",0x512,0x80000000,Creature-0-1-0-1-1727-0000336827,"Defias Worker",0xa48,0x80000000,0)",
            R"(12/29/2026 01:12:34.513-7  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-1-0-1-1727-0000336827,"Defias Worker",0xa48,0x80000000,0)",
            R"(12/29/2026 01:13:00.253-7  SWING_DAMAGE,Player-1-0A,"Aldric-Vale-Normal-US",0x511,0x80000000,Creature-0-1-0-1-1727-0000336B80,"Defias Worker",0x10a48,0x80000000,Player-1-0A,0000000000000000,1302,1344,584,80,1445,0,0,0,1,90,1000,0,-11248.63,1589.28,1415,2.3418,17,62,84,-1,1,0,0,0,nil,nil,nil)",
            R"(12/29/2026 01:13:10.764-7  PARTY_KILL,Player-1-0A,"Aldric-Vale-Normal-US",0x511,0x80000000,Creature-0-1-0-1-1727-0000336B80,"Defias Worker",0x10a48,0x80000000,0)",
            R"(12/29/2026 01:13:10.818-7  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-1-0-1-1727-0000336B80,"Defias Worker",0x10a48,0x80000000,0)",
        };
        const fs::path dir2 = dir.parent_path() / "live2";
        CombatTracker grp;
        grp.configure(dir2, {});
        Snapshot gs; gs.valid = true; gs.name = "Aldric"; gs.faction = "Alliance"; gs.race = "Night Elf"; gs.klass = "Warrior"; gs.zone = "Westfall";
        gs.quests = {Quest{"Bare", 40, 1, false}, Quest{"Old", 41, 1, false}};
        grp.setSnapshot(gs);
        grp.feed(parse(std::string("12/29/2026 01:11:40.000-7  SPELL_CAST_SUCCESS," + me + "," + me + ",2457,\"Battle Stance\",0x1")));   // identifies the player
        for (const auto& l : real) grp.feed(parse(l));
        grp.tick(decodeCombatEvent(parse(real.back())).epoch + 600);
        grp.save();
        const std::string gsum = grp.summary(), gj = grp.journalText();
        check(has(gsum, "Kills this session 2: ") && has(gsum, "Defias Magician x1") && has(gsum, "Defias Worker x1") && !has(gsum, "Henchman"),
              "kills: own killing blow and assisted kills count, others' kills do not");
        check(has(gsum, "Group kills (by others in your group): 2") && has(gj, "| 2 kills (+2 group kills) |"), "kills: group kills are counted separately");
        check(!has(gj, "Henchman") && has(gj, "Defias Magician | The Deadmines | 1 kills | 1/0/0/0/0/0/0") && has(gj, "Defias Worker | The Deadmines | 1 kills, per fight: 10s, 62 dealt, 0 taken"),
              "kills: group fights stay out of solo per-fight stats");
        CombatTracker grp2; grp2.configure(dir2, {}); grp2.setSnapshot(gs);
        check(grp2.journalText() == gj, "journal: group kills round-trip");
        CombatTracker pet;
        pet.feed(parse(at(0) + "SWING_DAMAGE," + me + "," + mob(1, "Wolf") + ",10,0,1,0,0,0,nil,nil,nil"));
        pet.feed(parse(at(1) + "PARTY_KILL,Pet-0-1-1,\"Fang\",0x1111,0x0," + mob(2, "Boar") + ",0"));
        check(has(pet.summary(), "Kills this session 1: Boar x1"), "kills: the player's pet earns credit");

        grp.applyLiveState("S|Aldric|19|0|0|Westfall\nQ|40|0|3,1|Bare|monster|5|3/5 Goretusk slain|2\nO|40|2|item|4|1/4 Goretusk Liver\nQ|41|0|2", t0);
        const auto& gq = grp.view().quests;
        check(gq.size() == 2 && questProgress(gq[0]) == "3/5 Goretusk, 1/4 Goretusk Liver" && !gq[0].partial && gq[1].objectives.empty(),
              "quests: live state creates objectives for known quests");
        grp.applyLiveState("S|Aldric|19|0|0|Westfall\nQ|40|0|4,1", t0 + 5);
        check(questProgress(grp.view().quests[0]) == "4/5 Goretusk, 1/4 Goretusk Liver", "quests: later counts update created objectives");

        CombatTracker calm;
        calm.setSnapshot(gs);
        log.clear();
        log.push_back(at(0) + "ZONE_CHANGE,0,\"Westfall\",0");
        hit(1, 1, "Defias Pillager", 300); burn(5, 1, "Defias Pillager", 92, 900); kill(9, 1, "Defias Pillager");
        log.push_back(at(100) + "PARTY_KILL,Player-1-0C,\"Brenna\",0x512,0x0," + mob(2, "Gilnid") + ",0");
        for (const auto& l : log) calm.feed(parse(l));
        calm.tick(t0 + 600);
        const std::string cp = calm.debriefPrompt();
        const DebriefCheck chk = calm.debriefCheck();
        check(!has(cp, "<mob>") && !has(cp, "twice") && !has(cp, "like \"") && has(cp, "Biggest hits taken: Fireball from Defias Pillager for 92") &&
              has(cp, "Use only the facts") && has(cp, "no tactics") && has(cp, "no PvP") && has(cp, "1 group kills"), "debrief: no example lesson, hits with source and spell");
        check(debriefProblem(chk, "Saved: Defias Pillagers in Westfall hit Aldric with Fireball for 92.").empty() &&
              debriefProblem(chk, "Noted. The Defias Pillager's Fireball did 92 damage.").empty(), "debrief check: accepts replies that fit the facts");
        check(has(debriefProblem(chk, "Saved: a Defias Pillager killed Aldric twice."), "0 deaths") &&
              debriefProblem(chk, "Saved: Aldric was nearly killed by a Defias Pillager.").empty(), "debrief check: no 'killed' without deaths");
        check(has(debriefProblem(chk, "Saved: Gilnid hits hard."), "Gilnid") && has(debriefProblem(chk, "Saved one lesson: Hogger Brutes hit for 90."), "Hogger Brutes") &&
              has(debriefProblem(chk, "I saved that Murlocs in Westfall hit hard."), "Murlocs"), "debrief check: mobs outside the facts are caught");
        const std::string fix = debriefCorrection(chk, "it says x");
        check(fix.rfind("[HermesVale session debrief]", 0) == 0 && has(fix, "memory tool") && has(fix, "Fireball from Defias Pillager for 92"), "debrief check: correction repeats the facts");
        check(stripPvpCloser("Saved one fact. Now queue for a battleground, champion, and crush them.") == "Saved one fact." &&
              stripPvpCloser("Saved 1.5 things. Done.") == "Saved 1.5 things. Done." && stripPvpCloser("Queue for a battleground.") == "Queue for a battleground.",
              "debrief: PvP closer is stripped");

        GameContext vc; fillTracked(grp, vc);
        const fs::path vf = dir.parent_path() / "voice.txt";
        writeFile(vf, "# rules\n[all]\nBe brief.\n[alliance]\nHail, {race}.\n[horde]\nBegone, {race}.\n");
        AppConfig vcfg;
        parseAppConfig("voice_rules = " + vf.string() + "\n[bot.a]\nkind = hermes_local\n[bot.b]\nkind = hermes_local\nvoice_rules = off\n", vcfg, err);
        finalizeConfig(vcfg);
        check(vcfg.bots.size() >= 2 && has(voiceRules(vcfg.bots[0], vc), "Be brief. Hail, Night Elf.") && voiceRules(vcfg.bots[1], vc).empty(), "voice rules: file section for the snapshot's faction");
        check(has(voiceRules(bot, vc), "is Alliance") && voiceRules(other, vc).empty(), "voice rules: generic default for local Hermes bots only");
        vc.snapshot.faction = "Horde"; vc.snapshot.race = "Orc";
        check(vcfg.bots.size() >= 2 && has(voiceRules(vcfg.bots[0], vc), "Begone, Orc.") && !has(voiceRules(vcfg.bots[0], vc), "Hail"), "voice rules: follow a faction change");
        vc.debrief = true;
        check(voiceRules(bot, vc).empty(), "voice rules: left out of debriefs");
        check(has(buildContextBlock(vc), "Race: Orc") && !has(buildContextBlock(vc), "Human"), "context: race comes from the snapshot");
        std::error_code ec; fs::remove_all(dir.parent_path().parent_path(), ec);
    }

    {
        hv::AppConfig mc;
        std::string err;
        const bool off = !mc.monitor.enabled && mc.monitor.includeContext && mc.monitor.injectNotes;
        check(off && hv::parseAppConfig("[monitor]\nenabled = true\ndiscord_token_file = /t\nchannel_id = 1\nreviewer_user_id = 2\nreviewer_name = Sage\ninclude_context = false\ninject_notes = false\n[discord]\nchannel_id = 3\n", mc, err) &&
              mc.warnings.empty() && mc.monitor.enabled && mc.monitor.tokenFile == "/t" && mc.monitor.channelId == "1" && mc.monitor.reviewerId == "2" &&
              mc.monitor.reviewerName == "Sage" && !mc.monitor.includeContext && !mc.monitor.injectNotes && mc.discord.channelId == "3", "monitor: [monitor] config section");
        hv::monitorSelfTest(check);
    }

    std::cout << (checks - failures) << "/" << checks << " checks passed\n";
    std::cout << (failures ? "self-test FAILED" : "self-test PASSED") << "\n";
    return failures ? 1 : 0;
}

fs::path exeDirectory(const char* argv0) {
    std::error_code ec;
    fs::path p = fs::absolute(fs::path(argv0), ec);
    return p.parent_path();
}

}  // namespace

int main(int argc, char** argv) {
    bool version = false, test = false, demo = false, doInstallAddon = false, forceInstall = false;
    bool watchWow = false, doToggle = false, showContext = false, replay = false;
    std::string wowRoot, configPath, wowheadQuery, askBot, askQuestion;
    hv::HudOptions hud;
    hud.exeDir = exeDirectory(argv[0]);

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--version" || arg == "-v") {
            version = true;
        } else if (arg == "--self-test") {
            test = true;
        } else if (arg == "--demo-state") {
            demo = true;
        } else if (arg == "--install-addon") {
            doInstallAddon = true;
        } else if (arg == "--force") {
            forceInstall = true;
        } else if (arg == "--watch-wow") {
            watchWow = true;
        } else if (arg == "--context") {
            showContext = true;
        } else if (arg == "--replay") {
            replay = true;
        } else if (arg == "--toggle") {
            doToggle = true;
        } else if (arg == "--help" || arg == "-h") {
            printUsage();
            return 0;
        } else if (arg == "--hotkey" && i + 1 < argc) {
            hud.hotkey = argv[++i];
        } else if ((arg == "--wow-root" || arg == "--config" || arg == "--exit-after" || arg == "--window-pos" || arg == "--wowhead" || arg == "--bot" || arg == "--ask") &&
                   i + 1 < argc) {
            const std::string value = argv[++i];
            if (arg == "--wow-root") wowRoot = value;
            else if (arg == "--config") configPath = value;
            else if (arg == "--wowhead") wowheadQuery = value;
            else if (arg == "--bot") askBot = value;
            else if (arg == "--ask") askQuestion = value;
            else if (arg == "--exit-after") hud.exitAfterSeconds = std::atof(value.c_str());
            else {
                const auto comma = value.find(',');
                if (comma != std::string::npos) {
                    hud.windowX = std::atoi(value.substr(0, comma).c_str());
                    hud.windowY = std::atoi(value.substr(comma + 1).c_str());
                }
            }
        } else {
            std::cerr << "unknown or incomplete option: " << arg << "\n";
            printUsage();
            return 2;
        }
    }

    if (doToggle) {
        std::string detail;
        const bool ok = hv::sendToggleToRunningInstance(detail);
        (ok ? std::cout : std::cerr) << detail << "\n";
        return ok ? 0 : 1;
    }
    if (version) {
        std::cout << "hermesvale " << kVersion << "\n";
        return 0;
    }
    if (test) return selfTest(wowRoot, configPath, hud.exeDir);
    if (doInstallAddon) {
        std::string msg;
        const bool ok = installAddon(wowRoot, hud.exeDir, forceInstall, msg);
        (ok ? std::cout : std::cerr) << msg << "\n";
        return ok ? 0 : 1;
    }
    if (!wowheadQuery.empty()) {
        const hv::WowheadResult r = hv::lookupWowhead(wowheadQuery, 5, 10);
        std::cout << hv::formatWowheadResult(r) << "\n";
        return r.ok ? 0 : 1;
    }

    if (!askQuestion.empty() || showContext || replay) {
        hv::AppConfig cfg;
        std::string cfgErr;
        const fs::path cfgPath = hv::findConfigFile(configPath, hud.exeDir);
        if (!cfgPath.empty()) {
            if (!hv::loadAppConfig(cfgPath, cfg, cfgErr)) {
                std::cerr << "Config error (" << cfgPath.string() << "): " << cfgErr << "\n";
                return 1;
            }
        }
        hv::finalizeConfig(cfg);
        std::string targetId = askBot.empty() ? cfg.activeBot : askBot;
        auto lc = [](std::string s) {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        };
        const hv::BotProfile* chosen = nullptr;
        for (const auto& b : cfg.bots) {
            if (lc(b.id) == lc(targetId) || lc(b.name) == lc(targetId)) {
                chosen = &b;
                break;
            }
        }
        if (!chosen) {
            std::cerr << "Bot not found: " << targetId << "\n";
            return 1;
        }
        hv::GameContext ctx;
        const hv::Discovery d = hv::discover(wowRoot.empty() ? cfg.wowRoot : wowRoot);
        if (!d.snapshots.empty()) {
            const hv::SnapshotResult sr = hv::loadSavedVariables(d.snapshots.front());
            ctx.hasSnapshot = sr.ok;
            if (sr.ok) ctx.snapshot = sr.snapshot;
        }
        hv::LookupConfig lcfg{cfg.autoWowhead, cfg.ahApiUrl, cfg.armoryUrl, cfg.warcraftlogsUrl, d.foreverDir, hud.exeDir};
        {
            hv::CombatTracker tracker;
            hv::attachTracker(tracker, cfg, lcfg);
            if (replay) tracker.setNotBefore(1);   // the whole log, ignoring lines already debriefed
            else tracker.setNotBefore(static_cast<long long>(std::time(nullptr)) - 4 * 3600);
            if (replay) ctx.snapshot.updated = 0;   // the ledger cannot be split across past sessions
            if (ctx.hasSnapshot) tracker.setSnapshot(ctx.snapshot);
            if (!d.foreverDir.empty()) {
                hv::CombatLogTail tail(d.foreverDir / "Logs");
                auto closeSession = [&] {
                    if (!tracker.lastActivity()) return;
                    tracker.tick(tracker.lastActivity() + 3600);
                    std::cout << "== Summary\n" << tracker.summary() << "== Debrief\n" << tracker.debriefPrompt();
                    tracker.setDebriefed(true);
                    tracker.endSession();
                };
                tail.setSink([&](const hv::CombatEvent& e) {
                    if (replay && tracker.lastActivity() && hv::decodeCombatEvent(e).epoch - tracker.lastActivity() > cfg.debriefIdleMinutes * 60LL) closeSession();
                    tracker.feed(e);
                });
                while (tail.poll()) {}
                if (replay) {
                    closeSession();
                    tracker.save();
                    std::cout << "== Journal " << tracker.journalPath().string() << "\n" << tracker.journalText();
                    return 0;
                }
                ctx.logFound = tail.hasFile();
                ctx.logZone = tail.zone();
            }
            std::string cmd, arg;
            if (hv::parseSlashCommand(askQuestion, cmd, arg) && cmd == "debrief") {
                if (!hv::prepareDebrief(tracker, *chosen, false, ctx, askQuestion)) { std::cerr << askQuestion << "\n"; return 1; }
            } else hv::fillTracked(tracker, ctx);
        }
        if (replay) { std::cerr << "No WoW folder found\n"; return 1; }
        if (showContext) { std::cout << hv::buildContextBlock(ctx) << hv::voiceRules(*chosen, ctx); return 0; }
        const auto t0 = std::chrono::steady_clock::now();
        hv::BotWorker worker;
        const std::uint64_t reqId = worker.ask(*chosen, askQuestion, ctx, lcfg, cfg.discord);
        std::vector<hv::BotReply> replies;
        while (replies.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            worker.collect(replies);
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        for (const auto& r : replies) {
            if (r.id != reqId) continue;
            std::cout << "[" << chosen->name << " | " << ms << " ms | " << (r.ok ? "ok" : "error") << "]\n"
                      << r.text << "\n";
            return r.ok ? 0 : 1;
        }
        return 1;
    }

    hud.wowRoot = wowRoot;
    hud.configPath = configPath;
    hud.demoState = demo;
    hud.watchWow = watchWow;
    return hv::runHud(hud);
}
