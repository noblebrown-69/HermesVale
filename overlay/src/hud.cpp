#include "hud.hpp"
#include "app_icon.hpp"

#include <SDL.h>
#include <SDL_opengl.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_sdl2.h"

#include "bot_router.hpp"
#include "setup_prompts.hpp"
#include "combat_log.hpp"
#include "pixel_bridge.hpp"
#include "answers_writer.hpp"
#include "chat_bridge.hpp"
#include "dock.hpp"
#include "saved_vars.hpp"
#include "watcher.hpp"
#include "wow_lookup.hpp"
#include "wow_paths.hpp"
#include "hotkey.hpp"
#include "wow_process.hpp"
#include <atomic>
#include <iostream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace hv {

namespace {

using Clock = std::chrono::steady_clock;

// ---- Palette: obsidian, ember, gold ------------------------------------------
constexpr ImVec4 rgb(int r, int g, int b, float a = 1.0f) {
    return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
}
const ImVec4 kObsidian = rgb(0x0d, 0x13, 0x13);
const ImVec4 kPanel = rgb(0x14, 0x1c, 0x1c);
const ImVec4 kPanelHi = rgb(0x1c, 0x28, 0x27);
const ImVec4 kLine = rgb(0x28, 0x3e, 0x3b);
const ImVec4 kGold = rgb(0x57, 0xc7, 0xa6);
const ImVec4 kEmber = rgb(0x4a, 0xa8, 0xd8);
const ImVec4 kText = rgb(0xed, 0xe3, 0xd3);
const ImVec4 kMuted = rgb(0x9c, 0x8d, 0x7a);
const ImVec4 kGreen = rgb(0x8f, 0xbf, 0x6a);

ImU32 col(const ImVec4& c, float alphaMul = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alphaMul));
}


// Background opacity and text brightness for the current frame. The window uses
// per-pixel alpha; only backgrounds fade, text keeps its alpha.
float gBgAlpha = 1.0f;
float gTextBright = 1.0f;

// Separates text from shapes: shape vertices all use the atlas white pixel.
// Backgrounds get the opacity; text gets the brightness plus a 1 px dark
// shadow copy drawn underneath so it reads over bright terrain.
void finishDrawData(ImDrawData* dd) {
    if (!dd) return;
    const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
    auto isWhite = [&](const ImVec2& uv) {
        return std::fabs(uv.x - white.x) < 1e-6f && std::fabs(uv.y - white.y) < 1e-6f;
    };
    auto alphaOf = [](ImU32 c) { return (c >> IM_COL32_A_SHIFT) & 0xFF; };
    for (int n = 0; n < dd->CmdListsCount; ++n) {
        ImDrawList* dl = dd->CmdLists[n];
        const int origVtx = dl->VtxBuffer.Size;
        std::vector<ImDrawVert> shadowVerts;
        std::vector<std::vector<ImDrawIdx>> shadowIdx(dl->CmdBuffer.Size);
        std::vector<bool> isText(origVtx, false);
        for (int c = 0; c < dl->CmdBuffer.Size; ++c) {
            const ImDrawCmd& cmd = dl->CmdBuffer[c];
            if (cmd.UserCallback) continue;
            for (unsigned int e = cmd.IdxOffset; e + 2 < cmd.IdxOffset + cmd.ElemCount; e += 3) {
                const ImDrawIdx idx[3] = {dl->IdxBuffer[e], dl->IdxBuffer[e + 1], dl->IdxBuffer[e + 2]};
                bool text = false;
                for (ImDrawIdx k : idx) {
                    if (!isWhite(dl->VtxBuffer[cmd.VtxOffset + k].uv)) text = true;
                }
                if (!text) continue;
                for (ImDrawIdx k : idx) {
                    const ImDrawIdx gi = static_cast<ImDrawIdx>(cmd.VtxOffset + k);
                    isText[gi] = true;
                    ImDrawVert sv = dl->VtxBuffer[gi];
                    sv.pos.x += 1.0f;
                    sv.pos.y += 1.0f;
                    sv.col = IM_COL32(0, 0, 0, static_cast<int>(alphaOf(sv.col) * 0.75f));
                    shadowIdx[c].push_back(static_cast<ImDrawIdx>(origVtx + shadowVerts.size()));
                    shadowVerts.push_back(sv);
                }
            }
        }
        for (int v = 0; v < origVtx; ++v) {
            ImDrawVert& vt = dl->VtxBuffer[v];
            if (!isText[v]) {
                const ImU32 a = static_cast<ImU32>(alphaOf(vt.col) * gBgAlpha + 0.5f);
                vt.col = (vt.col & ~(0xFFu << IM_COL32_A_SHIFT)) | (a << IM_COL32_A_SHIFT);
            } else {
                const ImU32 r = static_cast<ImU32>(((vt.col >> IM_COL32_R_SHIFT) & 0xFF) * gTextBright);
                const ImU32 g = static_cast<ImU32>(((vt.col >> IM_COL32_G_SHIFT) & 0xFF) * gTextBright);
                const ImU32 b = static_cast<ImU32>(((vt.col >> IM_COL32_B_SHIFT) & 0xFF) * gTextBright);
                vt.col = (vt.col & (0xFFu << IM_COL32_A_SHIFT)) | (r << IM_COL32_R_SHIFT) |
                         (g << IM_COL32_G_SHIFT) | (b << IM_COL32_B_SHIFT);
            }
        }
        if (shadowVerts.empty()) continue;
        for (const auto& sv : shadowVerts) dl->VtxBuffer.push_back(sv);
        std::vector<ImDrawIdx> out;
        std::vector<std::pair<unsigned int, unsigned int>> ranges;
        for (int c = 0; c < dl->CmdBuffer.Size; ++c) {
            const ImDrawCmd& cmd = dl->CmdBuffer[c];
            const unsigned int start = static_cast<unsigned int>(out.size());
            out.insert(out.end(), shadowIdx[c].begin(), shadowIdx[c].end());
            if (!cmd.UserCallback) {
                for (unsigned int e = cmd.IdxOffset; e < cmd.IdxOffset + cmd.ElemCount; ++e) out.push_back(dl->IdxBuffer[e]);
            }
            ranges.push_back({start, static_cast<unsigned int>(out.size()) - start});
        }
        dl->IdxBuffer.resize(static_cast<int>(out.size()));
        for (std::size_t i = 0; i < out.size(); ++i) dl->IdxBuffer[static_cast<int>(i)] = out[i];
        for (int c = 0; c < dl->CmdBuffer.Size; ++c) {
            dl->CmdBuffer[c].IdxOffset = ranges[c].first;
            dl->CmdBuffer[c].ElemCount = ranges[c].second;
        }
    }
}


#if defined(__linux__)
#include <dlfcn.h>
// SDL picks a 24-bit visual even when GL alpha is requested, and a 24-bit
// window has no alpha channel, so the compositor shows it opaque. Ask SDL for
// a 32-bit TrueColor visual so per-pixel alpha reaches the compositor.
void preferArgbVisual() {
    struct Vis { void* visual; unsigned long visualid; int screen; int depth; int klass;
                 unsigned long r, g, b; int cmap; int bits; };
    void* lib = dlopen("libX11.so.6", RTLD_LAZY);
    if (!lib) return;
    using OpenFn = void* (*)(const char*);
    using InfoFn = Vis* (*)(void*, long, Vis*, int*);
    using FreeFn = int (*)(void*);
    using CloseFn = int (*)(void*);
    auto openDisplay = reinterpret_cast<OpenFn>(dlsym(lib, "XOpenDisplay"));
    auto getInfo = reinterpret_cast<InfoFn>(dlsym(lib, "XGetVisualInfo"));
    auto freeFn = reinterpret_cast<FreeFn>(dlsym(lib, "XFree"));
    auto closeDisplay = reinterpret_cast<CloseFn>(dlsym(lib, "XCloseDisplay"));
    if (!openDisplay || !getInfo || !freeFn || !closeDisplay) return;
    void* dpy = openDisplay(nullptr);
    if (!dpy) return;
    Vis templ{};
    templ.depth = 32;
    templ.klass = 4;  // TrueColor
    int n = 0;
    Vis* list = getInfo(dpy, 0x04 | 0x08, &templ, &n);  // VisualDepthMask | VisualClassMask
    if (list && n > 0) {
        char id[32];
        std::snprintf(id, sizeof(id), "0x%lx", list[0].visualid);
        SDL_SetHint(SDL_HINT_VIDEO_X11_WINDOW_VISUALID, id);
    }
    if (list) freeFn(list);
    closeDisplay(dpy);
}
#endif



void setAppIcon(SDL_Window* w) {
    SDL_Surface* icon = SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<unsigned char*>(kAppIconRGBA), kAppIconSize, kAppIconSize, 32,
        kAppIconSize * 4, SDL_PIXELFORMAT_RGBA32);
    if (!icon) return;
    SDL_SetWindowIcon(w, icon);
    SDL_FreeSurface(icon);
}

void applyTheme(float surfaceAlpha) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 10.0f;
    s.ChildRounding = 8.0f;
    s.FrameRounding = 6.0f;
    s.PopupRounding = 8.0f;
    s.GrabRounding = 6.0f;
    s.ScrollbarRounding = 6.0f;
    s.WindowBorderSize = 0.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 0.0f;
    s.PopupBorderSize = 1.0f;
    s.WindowPadding = ImVec2(0, 0);
    s.FramePadding = ImVec2(9, 6);
    s.ItemSpacing = ImVec2(8, 7);
    s.ScrollbarSize = 8.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = kMuted;
    c[ImGuiCol_WindowBg] = ImVec4(kObsidian.x, kObsidian.y, kObsidian.z, surfaceAlpha);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = rgb(0x12, 0x1a, 0x1a, 0.98f);
    c[ImGuiCol_Border] = ImVec4(kLine.x, kLine.y, kLine.z, 0.9f);
    c[ImGuiCol_FrameBg] = kPanel;
    c[ImGuiCol_FrameBgHovered] = kPanelHi;
    c[ImGuiCol_FrameBgActive] = kPanelHi;
    c[ImGuiCol_Button] = kPanelHi;
    c[ImGuiCol_ButtonHovered] = rgb(0x24, 0x38, 0x36);
    c[ImGuiCol_ButtonActive] = rgb(0x4a, 0x36, 0x24);
    c[ImGuiCol_Header] = rgb(0x3a, 0x2c, 0x1e);
    c[ImGuiCol_HeaderHovered] = rgb(0x4a, 0x36, 0x24);
    c[ImGuiCol_HeaderActive] = rgb(0x55, 0x3e, 0x28);
    c[ImGuiCol_SliderGrab] = kGold;
    c[ImGuiCol_SliderGrabActive] = kEmber;
    c[ImGuiCol_CheckMark] = kGold;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = kLine;
    c[ImGuiCol_ScrollbarGrabHovered] = kMuted;
    c[ImGuiCol_Separator] = kLine;
    c[ImGuiCol_TextSelectedBg] = ImVec4(kGold.x, kGold.y, kGold.z, 0.35f);
}

// ---- Fonts ---------------------------------------------------------------------
std::string findFont(bool bold) {
    std::vector<fs::path> candidates;
#ifdef _WIN32
    const fs::path fonts = fs::path(envOrEmpty("WINDIR").empty() ? "C:\\Windows" : envOrEmpty("WINDIR")) / "Fonts";
    if (bold) candidates = {fonts / "seguisb.ttf", fonts / "segoeuib.ttf", fonts / "arialbd.ttf"};
    else candidates = {fonts / "segoeui.ttf", fonts / "arial.ttf"};
#else
    if (bold) candidates = {"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                            "/usr/share/fonts/truetype/liberation2/LiberationSans-Bold.ttf",
                            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
                            "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"};
    else candidates = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                       "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
                       "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                       "/usr/share/fonts/TTF/DejaVuSans.ttf"};
#endif
    std::error_code ec;
    for (const auto& p : candidates)
        if (fs::is_regular_file(p, ec)) return p.string();
    return {};
}

// ---- Demo fixtures -------------------------------------------------------------
const char* kDemoSavedVars = R"LUA(
HermesValeDB = {
	["version"] = "0.1.0",
	["reason"] = "ZONE_CHANGED_NEW_AREA",
	["updated"] = 0,
	["character"] = {
		["name"] = "Tharok",
		["realm"] = "Blackrock",
		["class"] = "Warrior",
		["classFile"] = "WARRIOR",
		["level"] = 24,
		["faction"] = "Horde",
	},
	["zone"] = {
		["name"] = "The Barrens",
		["subzone"] = "The Crossroads",
		["mapID"] = 1413,
		["mapName"] = "The Barrens",
		["x"] = 51.5,
		["y"] = 30.9,
	},
	["quests"] = {
		{
			["title"] = "Lost in Battle",
			["questID"] = 4921,
			["level"] = 25,
			["complete"] = false,
		}, -- [1]
		{
			["title"] = "Disrupt the Attacks",
			["questID"] = 871,
			["level"] = 25,
			["objectives"] = { { ["text"] = "Razormane Water Seeker slain: 3/8", ["type"] = "monster", ["have"] = 3, ["need"] = 8 } },
			["complete"] = false,
		}, -- [2]
		{
			["title"] = "Raptor Thieves",
			["questID"] = 869,
			["level"] = 16,
			["complete"] = true,
		}, -- [3]
		{
			["title"] = "Harpy Raiders",
			["questID"] = 867,
			["level"] = 18,
			["complete"] = false,
		}, -- [4]
	},
	["bags"] = {
		["slots"] = 52,
		["used"] = 37,
		["free"] = 15,
		["money"] = 128436,
	},
}
)LUA";

const char* kDemoCombatLog =
    "12/28 19:41:02.114  ZONE_CHANGE,1413,\"The Barrens\",0\n"
    "12/28 19:42:10.502  SPELL_CAST_SUCCESS,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-1,\"Razormane Scout\",0xa48,0x0,78,\"Heroic Strike\",0x1\n"
    "12/28 19:42:10.910  SWING_DAMAGE,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-1,\"Razormane Scout\",0xa48,0x0,142,0,1,0,0,0,nil,nil,nil\n"
    "12/28 19:42:12.377  SWING_DAMAGE,Creature-0-1,\"Razormane Scout\",0xa48,0x0,Player-1-0001,\"Tharok\",0x511,0x0,38,0,1,0,0,0,nil,nil,nil\n"
    "12/28 19:42:14.020  SPELL_CAST_SUCCESS,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-1,\"Razormane Scout\",0xa48,0x0,772,\"Rend\",0x1\n"
    "12/28 19:42:17.645  PARTY_KILL,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-1,\"Razormane Scout\",0xa48,0x0\n"
    "12/28 19:42:17.646  UNIT_DIED,0000000000000000,nil,0x80000000,0x80000000,Creature-0-1,\"Razormane Scout\",0xa48,0x0\n"
    "12/28 19:43:40.118  SWING_DAMAGE,Creature-0-2,\"Razormane Water Seeker\",0xa48,0x0,Player-1-0001,\"Tharok\",0x511,0x0,45,0,1,0,0,0,nil,nil,nil\n"
    "12/28 19:43:44.731  PARTY_KILL,Player-1-0001,\"Tharok\",0x511,0x0,Creature-0-2,\"Razormane Water Seeker\",0xa48,0x0\n";

// Writes the demo fixtures under a fresh temp folder shaped like _forever_.
fs::path writeDemoRoot() {
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec) /
                          ("bgm-demo-" + std::to_string(static_cast<long long>(std::time(nullptr))));
    const fs::path sv = root / "WTF" / "Account" / "DEMO" / "SavedVariables";
    fs::create_directories(sv, ec);
    fs::create_directories(root / "Logs", ec);
    fs::create_directories(root / "Interface", ec);
    std::ofstream(sv / "HermesVale.lua") << kDemoSavedVars;
    std::ofstream(root / "Logs" / "WoWCombatLog-demo.txt") << kDemoCombatLog;
    return root;
}

std::string ageString(fs::file_time_type t) {
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        t - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now() - sys).count();
    if (secs < 0) return "just now";
    if (secs < 60) return std::to_string(secs) + "s ago";
    if (secs < 3600) return std::to_string(secs / 60) + " min ago";
    if (secs < 86400) return std::to_string(secs / 3600) + " h ago";
    return std::to_string(secs / 86400) + " d ago";
}

// ---- Chat ----------------------------------------------------------------------
struct ChatEntry {
    enum class Who { User, Bot, Note, Alert } who;
    std::string speaker;
    std::string text;
    bool pending = false;
    std::uint64_t requestId = 0;
    std::string badge;
    std::string askPrompt;
    double pendingSince = 0.0;
    bool fromGame = false;
    Verdict verdict = Verdict::None;
    std::string correction{};
    bool dockCorrection = false;
};

// ---- App state -------------------------------------------------------------------
struct App {
    HudOptions opts;
    SDL_Window* window = nullptr;

    AppConfig config;
    std::string configSource;
    int activeBot = 0;

    fs::path foreverDir;
    fs::path snapshotPath;
    fs::file_time_type snapshotTime{};
    Snapshot snapshot;
    bool hasSnapshot = false;
    std::string snapshotAge;

    std::unique_ptr<CombatLogTail> tail;
    std::unique_ptr<ChatLogTail> chatLog;
    bool gameQuestionSeen = false;
    bool showForGameQuestion = false;

    std::unique_ptr<Monitor> monitor;   // outlives the worker
    std::string endNotice;
    std::unique_ptr<BotWorker> worker;
    std::vector<ChatEntry> chat;
    char input[1024] = "";
    bool focusInput = true;
    bool scrollToBottom = true;

    bool watchMode = false;
    GameWatcher watcher;
    CombatTracker tracker;
    double lastJournal = 0.0;
    std::uint64_t debriefId = 0;
    std::string skipped;
    double copiedUntil = 0.0;

    float opacity = 0.90f;
    float textBrightness = 1.0f;
    bool collapsed = false;
    bool contextOpen = false;
    bool showOpacity = false;
    bool showPrompts = false;
    int copiedPromptIdx = -1;
    double promptCopiedUntil = 0.0;
    int expandedW = 560, expandedH = 660;
    bool running = true;
    bool watchWow = false;     // --watch-wow session
    struct PendingGameAsk {
        std::string tag;
        std::string botId;
        std::string botName;
        std::string question;
    };
    std::unordered_map<std::uint64_t, PendingGameAsk> pendingGameAsks;
    std::unordered_set<std::string> seenGameTags;
    AnswersStore answersStore;
    bool visible = true;
    bool dockEnabled = true;
    int dockOffsetX = 0;
    int dockOffsetY = 0;
    bool dockPanelOpen = false;
    NormalizedRect dockRect;
    bool dockVisible = false;
    ScreenRect dockLastRect;
    double lastDockPoll = -10.0;
    WowWindowInfo dockWow;
    SDL_Window* dockWindow = nullptr;
    ImGuiContext* mainImGui = nullptr;
    ImGuiContext* dockImGui = nullptr;
    ImFont* dockRegular = nullptr;
    ImFont* dockBold = nullptr;
    bool dockScrollToBottom = false;
    bool wowRunning = false;
    bool hideRequested = false;

    double lastPoll = -10.0;
    bool dragging = false;
    int dragDX = 0, dragDY = 0;

    const BotProfile& bot() const { return config.bots[static_cast<std::size_t>(activeBot)]; }
    LookupConfig lookupConfig() const {
        return LookupConfig{config.ahApiUrl, config.armoryUrl,
                            config.warcraftlogsUrl, foreverDir, opts.exeDir};
    }
};

GameContext currentContext(const App& app);

// Sends the once-per-session learning turn. Returns 0 and fills why when skipped.
std::uint64_t sendDebrief(App& app, const BotProfile& bot, bool automatic, std::string& why) {
    GameContext c;
    if (!prepareDebrief(app.tracker, bot, automatic, c, why)) return 0;
    std::cout << "debrief: sending " << why.size() << " chars (" << (automatic ? "auto" : "manual") << ") to " << bot.name << std::endl;
    app.debriefId = app.worker->ask(bot, why, c, app.lookupConfig(), app.config.discord);
    return app.debriefId;
}

void finishSession(App& app) {
    std::string why;
    if (!app.opts.demoState && app.config.debrief && sendDebrief(app, app.bot(), true, why))
        app.chat.push_back({ChatEntry::Who::Bot, app.bot().name, "", true, app.debriefId, {}, {}, static_cast<double>(SDL_GetTicks64()) / 1000.0});
    app.tracker.setDebriefed(true);
    app.tracker.endSession();
}

bool isDebrief(const std::string& q) { std::string cmd, arg; return parseSlashCommand(q, cmd, arg) && cmd == "debrief"; }

void refreshSources(App& app, bool force, double nowSeconds) {
    std::string root = app.opts.wowRoot.empty() ? app.config.wowRoot : app.opts.wowRoot;
    const Discovery d = discover(root);
    std::error_code ec;
    if (d.foreverDir != app.foreverDir || force) {
        app.foreverDir = d.foreverDir;
        app.tail = d.foreverDir.empty() ? nullptr
                                        : std::make_unique<CombatLogTail>(d.foreverDir / "Logs");
        const long long nowT = static_cast<long long>(std::time(nullptr));
        if (app.opts.demoState) app.tracker.configure({}, loadQuestData(app.lookupConfig()));
        else {
            attachTracker(app.tracker, app.config, app.lookupConfig());
            // Replay recent history only while WoW runs; otherwise wait for new lines.
            app.tracker.setNotBefore(wowIsRunning() ? nowT - 4 * 3600 : nowT);
        }
        if (app.tail) app.tail->setSink([t = &app.tracker](const CombatEvent& e) { t->feed(e); });
        if (!d.foreverDir.empty()) {
            app.answersStore.loadIfPresent(d.foreverDir / "Interface" / "AddOns" / "HermesVale" / "Answers.lua");
        }
        app.snapshotPath.clear();
    }
    const fs::path newest = d.snapshots.empty() ? fs::path() : d.snapshots.front();
    if (newest != app.snapshotPath) {
        app.snapshotPath = newest;
        app.snapshotTime = {};
    }
    if (!app.snapshotPath.empty()) {
        const auto t = fs::last_write_time(app.snapshotPath, ec);
        if (!ec && (t != app.snapshotTime || force)) {
            app.snapshotTime = t;
            const SnapshotResult r = loadSavedVariables(app.snapshotPath);
            app.hasSnapshot = r.ok;
            if (r.ok) {
                app.snapshot = r.snapshot;
                app.tracker.setSnapshot(r.snapshot);
            }
        }
        app.snapshotAge = ageString(app.snapshotTime);
    } else {
        app.hasSnapshot = false;
    }
    const long long wall = static_cast<long long>(std::time(nullptr));
    if (app.tail) {
        if (force) app.tracker.setLive(false);
        app.tail->poll();
        if (force) while (app.tail->poll()) {}
        app.tracker.setLive(true);
    }
    if (!app.opts.demoState) {
        app.tracker.tick(wall);
        const long long last = app.tracker.lastActivity();
        if (last && wall - last > app.config.debriefIdleMinutes * 60LL) {
            // Replayed history that went idle before the HUD started ends silently.
            if (force) { app.tracker.setDebriefed(true); app.tracker.endSession(); }
            else finishSession(app);
        }
        if (nowSeconds - app.lastJournal >= 300 || (app.lastJournal == 0 && nowSeconds > 5)) {
            app.lastJournal = nowSeconds;
            if (app.tracker.save()) std::cout << "journal: wrote " << app.tracker.journalPath().string() << std::endl;
        }
    }

    // Deaths show by default; every other tip needs Watch mode.
    auto insights = app.tracker.takeInsights();
    if (!app.watchMode) {
        if (!app.config.deathTips) insights.clear();
        std::erase_if(insights, [](const Insight& i) { return !i.death; });
        if (insights.empty()) return;
    }
    const std::uint64_t totalLines = app.tail ? app.tail->totalLines() : 0;
    GameContext c2 = app.watchMode ? currentContext(app) : GameContext{};
    c2.tracked = true;
    c2.insights = std::move(insights);
    for (const auto& a : app.watcher.update(c2, totalLines, nowSeconds)) {
        if (a.kind == WatchKind::PlayerDeath || a.kind == WatchKind::Danger) std::cout << "tip: " << a.title << ": " << a.detail << std::endl;
        ChatEntry ce;
        ce.who = ChatEntry::Who::Alert;
        ce.speaker = a.title;
        ce.text = a.detail;
        ce.badge = watchKindLabel(a.kind);
        ce.askPrompt = a.askPrompt;
        app.chat.push_back(std::move(ce));
        app.scrollToBottom = true;
    }
}

GameContext currentContext(const App& app) {
    GameContext c;
    c.hasSnapshot = app.hasSnapshot;
    c.snapshot = app.snapshot;
    c.snapshotAge = app.hasSnapshot ? app.snapshotAge : std::string();
    if (app.tail) {
        c.logFound = app.tail->hasFile();
        c.logLive = app.tail->live();
        c.logZone = app.tail->zone();
        for (const auto& e : app.tail->recent()) c.recentCombat.push_back(e);
    }
    fillTracked(app.tracker, c);
    return c;
}

std::uint64_t askBot(App& app, const BotProfile& bot, const std::string& q) {
    if (!isDebrief(q)) return app.worker->ask(bot, q, currentContext(app), app.lookupConfig(), app.config.discord);
    std::string why;
    const std::uint64_t id = sendDebrief(app, bot, false, why);
    if (!id) app.skipped = why;
    return id;
}

void submit(App& app, const std::string& text) {
    std::string q = text;
    while (!q.empty() && std::isspace(static_cast<unsigned char>(q.back()))) q.pop_back();
    std::size_t first = 0;
    while (first < q.size() && std::isspace(static_cast<unsigned char>(q[first]))) ++first;
    q = q.substr(first);
    if (q.empty()) return;
    const double nowSec = static_cast<double>(SDL_GetTicks64()) / 1000.0;
    app.chat.push_back({ChatEntry::Who::User, "You", q, false, 0, {}, {}, 0.0});
    const std::uint64_t id = askBot(app, app.bot(), q);
    if (!id) { app.chat.push_back({ChatEntry::Who::Note, "Overlay", app.skipped, false, 0, {}, {}, 0.0}); app.scrollToBottom = true; return; }
    std::string cmd, arg;
    const std::string speaker = parseSlashCommand(q, cmd, arg) && cmd != "debrief"
                                    ? ((cmd == "wowhead" || cmd == "wh" || cmd == "ah" || cmd == "price")
                                           ? "Lookup"
                                           : "Overlay")
                                    : app.bot().name;
    app.chat.push_back({ChatEntry::Who::Bot, speaker, "", true, id, {}, {}, nowSec});
    app.scrollToBottom = true;
}

const BotProfile& botForGameQuestion(App& app, const std::string& id) {
    if (!id.empty()) {
        for (std::size_t i = 0; i < app.config.bots.size(); ++i) {
            const BotProfile& b = app.config.bots[i];
            std::string name = b.name;
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (b.id == id || name == id) return b;
        }
    }
    return app.bot();
}

// Chat-log bridge: tagged questions that reach Logs/WoWChatLog.txt (for
// example from a custom channel) are routed to the chosen persona. The HUD
// input box, focused by the show/hide hotkey, is the primary way to ask.
// Pixel bridge: the addon paints questions and dock markers as colour cells
// along the top edge of the WoW client. Read-only screen capture, no input.
const BotProfile& botForPixelIndex(App& app, std::uint8_t index) {
    if (index >= 1) {
        std::vector<const BotProfile*> ordered;
        for (const auto& b : app.config.bots) {
            if (b.id == app.config.activeBot && b.kind != BotKind::Demo) ordered.push_back(&b);
        }
        for (const auto& b : app.config.bots) {
            if (b.id != app.config.activeBot && b.kind != BotKind::Demo) ordered.push_back(&b);
        }
        if (index <= ordered.size()) return *ordered[index - 1];
    }
    return app.bot();
}

void pollGameChat(App& app) {
    static PixelAssembler assembler;
    static double lastCapture = -10.0;
    static WowWindowInfo wow;
    const double nowSec = static_cast<double>(SDL_GetTicks64()) / 1000.0;
    if (nowSec - lastCapture < 0.066) return;
    lastCapture = nowSec;
    wow = queryWowWindow(nativeWindowId(app.window), app.dockWindow ? nativeWindowId(app.dockWindow) : 0);
    if (!wow.found || !wow.visible) return;
    RgbImage band;
    if (!captureWowTopBand(wow.client, 96, band)) return;
    PixelFrame frame;
    if (!decodePixelStrip(band, frame)) return;
    PixelMessage msg;
    if (!assembler.feed(frame, msg)) return;

    switch (msg.type) {
        case PixelMsgType::PanelOpen:
            app.dockPanelOpen = true;
            if (msg.rect.valid) app.dockRect = msg.rect;
            app.lastDockPoll = -10.0;
            std::cout << "pixel-bridge: panel opened" << (msg.rect.valid ? " (rect updated)" : "") << std::endl;
            return;
        case PixelMsgType::PanelClose:
            app.dockPanelOpen = false;
            app.lastDockPoll = -10.0;
            std::cout << "pixel-bridge: panel closed" << std::endl;
            return;
        case PixelMsgType::DockOn:
            app.dockEnabled = true;
            if (msg.rect.valid) app.dockRect = msg.rect;
            app.lastDockPoll = -10.0;
            std::cout << "pixel-bridge: dock enabled" << std::endl;
            return;
        case PixelMsgType::DockOff:
            app.dockEnabled = false;
            app.lastDockPoll = -10.0;
            std::cout << "pixel-bridge: dock disabled" << std::endl;
            return;
        case PixelMsgType::Nudge:
            app.dockOffsetX = msg.nudgeX;
            app.dockOffsetY = msg.nudgeY;
            app.lastDockPoll = -10.0;
            std::cout << "pixel-bridge: dock nudge " << msg.nudgeX << "," << msg.nudgeY << std::endl;
            return;
        case PixelMsgType::LiveState: {
            const int before = app.tracker.view().level;
            app.tracker.applyLiveState(msg.text, static_cast<long long>(std::time(nullptr)));
            const int level = app.tracker.view().level;
            std::cout << "pixel-bridge: live state, level " << level << std::endl;
            if (level != before && !app.opts.demoState && app.tracker.save())
                std::cout << "journal: wrote " << app.tracker.journalPath().string() << std::endl;
            return;
        }
        case PixelMsgType::Question:
            break;
    }
    if (msg.text.empty()) return;
    const BotProfile& bot = botForPixelIndex(app, msg.bot);
    app.chat.push_back({ChatEntry::Who::User, "You (in game)", msg.text, false, 0, {}, {}, 0.0, true});
    const std::uint64_t id = askBot(app, bot, msg.text);
    if (!id) {
        app.chat.push_back({ChatEntry::Who::Note, bot.name, app.skipped, false, 0, {}, {}, 0.0, true});
        app.scrollToBottom = app.dockScrollToBottom = true;
        if (msg.rect.valid) { app.dockRect = msg.rect; app.dockPanelOpen = true; app.lastDockPoll = -10.0; }
        else app.showForGameQuestion = true;
        return;
    }
    char tag[8];
    std::snprintf(tag, sizeof(tag), "%02x", static_cast<unsigned>(msg.seq));
    app.pendingGameAsks[id] = App::PendingGameAsk{tag, bot.id, bot.name, msg.text};
    app.chat.push_back({ChatEntry::Who::Bot, bot.name, "", true, id, {}, {}, nowSec, true});
    app.scrollToBottom = true;
    app.dockScrollToBottom = true;
    app.gameQuestionSeen = true;
    if (msg.rect.valid) {
        app.dockRect = msg.rect;
        app.dockPanelOpen = true;
        app.lastDockPoll = -10.0;
    }
    if (!app.dockEnabled || !app.dockRect.valid) {
        app.showForGameQuestion = true;
    }
    std::cout << "pixel-bridge: question from game [#" << tag << "]"
              << (msg.rect.valid ? " [docked]" : "")
              << " -> " << bot.name << ": " << msg.text << std::endl;
}

void collectReplies(App& app) {
    std::vector<BotReply> replies;
    app.worker->collect(replies);
    for (const auto& r : replies) {
        if (r.id == app.debriefId && !r.ok) app.tracker.setDebriefed(false);
        for (auto& e : app.chat) {
            if (e.pending && e.requestId == r.id) {
                e.pending = false;
                e.text = r.text;
                if (!r.ok) e.who = ChatEntry::Who::Note;
                if (e.speaker != "You")
                    std::cout << "chat-bridge: reply from " << e.speaker << ": " << r.text << std::endl;
                app.scrollToBottom = true;
                app.dockScrollToBottom = true;
                break;
            }
        }
        const auto pit = app.pendingGameAsks.find(r.id);
        if (pit != app.pendingGameAsks.end()) {
            const App::PendingGameAsk meta = pit->second;
            app.pendingGameAsks.erase(pit);
            if (!app.foreverDir.empty()) {
                AnswerRecord rec;
                rec.tag = meta.tag;
                rec.bot = meta.botId;
                rec.botName = meta.botName;
                rec.question = meta.question;
                rec.answer = r.text;
                rec.time = static_cast<std::int64_t>(std::time(nullptr));
                app.answersStore.add(std::move(rec));
                const fs::path ansPath = app.foreverDir / "Interface" / "AddOns" / "HermesVale" / "Answers.lua";
                std::string err;
                if (app.answersStore.save(ansPath, err)) {
                    std::cout << "chat-bridge: wrote " << ansPath.string()
                              << (meta.tag.empty() ? " (" : " (tag #" + meta.tag + ", ")
                              << app.answersStore.records().size() << " stored)" << std::endl;
                } else {
                    std::cerr << "chat-bridge: failed to write Answers.lua: " << err << std::endl;
                }
            }
        }
    }
    if (!app.monitor) return;
    if (!app.endNotice.empty() && !app.worker->busy()) { app.monitor->notice(app.endNotice); app.endNotice.clear(); }
    std::vector<Review> reviews;
    app.monitor->collect(reviews);
    for (const auto& r : reviews) {
        const auto latest = std::find_if(app.chat.rbegin(), app.chat.rend(), [](const ChatEntry& e) { return e.fromGame; });
        for (auto& e : app.chat) {
            if (e.requestId != r.requestId || e.who != ChatEntry::Who::Bot) continue;
            e.verdict = r.verdict;
            e.correction = r.correction.empty() ? std::string() : app.monitor->reviewerName() + ": " + r.correction;
            e.dockCorrection = !e.correction.empty() && latest != app.chat.rend() && &*latest == &e;
            if (&e == &app.chat.back()) app.scrollToBottom = true;
            if (e.dockCorrection) app.dockScrollToBottom = true;
            std::cout << "monitor: [HV#" << r.tag << "] shown in HUD history" << (e.dockCorrection ? " and docked box" : "") << std::endl;
            break;
        }
        if (!r.requestId) std::cout << "monitor: [HV#" << r.tag << "] not shown: the HUD replaced that debrief reply" << std::endl;
    }
}

// ---- Drawing helpers -------------------------------------------------------------

// Small vector icons drawn by hand so the UI never depends on glyph coverage.
enum class Icon { Minus, Close, ChevronDown, ChevronUp, Drop };

void drawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float r, ImU32 color) {
    const float t = 1.6f;
    switch (icon) {
        case Icon::Minus:
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), color, t);
            break;
        case Icon::Close:
            dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), color, t);
            dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), color, t);
            break;
        case Icon::ChevronDown:
            dl->AddLine(ImVec2(c.x - r, c.y - r * 0.5f), ImVec2(c.x, c.y + r * 0.5f), color, t);
            dl->AddLine(ImVec2(c.x, c.y + r * 0.5f), ImVec2(c.x + r, c.y - r * 0.5f), color, t);
            break;
        case Icon::ChevronUp:
            dl->AddLine(ImVec2(c.x - r, c.y + r * 0.5f), ImVec2(c.x, c.y - r * 0.5f), color, t);
            dl->AddLine(ImVec2(c.x, c.y - r * 0.5f), ImVec2(c.x + r, c.y + r * 0.5f), color, t);
            break;
        case Icon::Drop:  // half-filled circle: opacity
            dl->AddCircle(c, r, color, 20, t);
            dl->PathArcTo(c, r - 1.0f, -1.5708f, 1.5708f, 12);
            dl->PathLineTo(c);
            dl->PathFillConvex(color);
            break;
    }
}

bool iconButton(const char* id, Icon icon, const char* tooltip, bool active = false) {
    const float sz = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(sz, sz));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered || active)
        dl->AddRectFilled(p, ImVec2(p.x + sz, p.y + sz), col(hovered ? kPanelHi : kPanel), 6.0f);
    drawIcon(dl, icon, ImVec2(p.x + sz * 0.5f, p.y + sz * 0.5f), sz * 0.20f,
             col(hovered || active ? kGold : kMuted));
    if (hovered && tooltip) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}

void drawEmblem(ImDrawList* dl, ImVec2 c, float r) {
    // A small mountain silhouette with an ember glow: Blackrock Mountain.
    dl->AddCircleFilled(c, r * 1.15f, col(kEmber, 0.16f), 24);
    const ImVec2 pts[5] = {ImVec2(c.x - r, c.y + r * 0.7f), ImVec2(c.x - r * 0.35f, c.y - r * 0.35f),
                           ImVec2(c.x - r * 0.05f, c.y + r * 0.05f), ImVec2(c.x + r * 0.35f, c.y - r * 0.75f),
                           ImVec2(c.x + r, c.y + r * 0.7f)};
    dl->AddPolyline(pts, 5, col(kGold), 0, 1.8f);
    dl->AddLine(ImVec2(c.x - r * 1.05f, c.y + r * 0.72f), ImVec2(c.x + r * 1.05f, c.y + r * 0.72f),
                col(kEmber), 1.6f);
}

// ---- Layout ------------------------------------------------------------------------

constexpr float kHeaderH = 46.0f;
constexpr float kPad = 12.0f;

// Rewrites or appends one top-level key in config.ini, keeping everything else.
void saveDisplaySetting(App& app, const std::string& key, int percent) {
    if (app.configSource.empty()) return;
    std::ifstream in(app.configSource);
    std::vector<std::string> lines;
    std::string line;
    bool done = false;
    while (std::getline(in, line)) {
        std::string t = line;
        const auto eq = t.find(0x3d);
        std::string k = eq == std::string::npos ? "" : t.substr(0, eq);
        while (!k.empty() && (k.back() == 32 || k.back() == 9)) k.pop_back();
        const auto b = k.find_first_not_of(" 	");
        if (b != std::string::npos) k = k.substr(b);
        if (!done && k == key && !t.empty() && t[0] != 0x5b) {
            lines.push_back(key + " = " + std::to_string(percent));
            done = true;
        } else {
            lines.push_back(line);
        }
        if (!done && !t.empty() && t[0] == 0x5b) {  // first section: insert before it
            lines.insert(lines.end() - 1, key + " = " + std::to_string(percent));
            done = true;
        }
    }
    in.close();
    if (!done) lines.push_back(key + " = " + std::to_string(percent));
    std::ofstream out(app.configSource, std::ios::trunc);
    for (const auto& l : lines) out << l << "\n";
}

void drawHeader(App& app, ImFont* bold) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const float ww = ImGui::GetWindowWidth();

    // Header background and ember underline.
    dl->AddRectFilled(wp, ImVec2(wp.x + ww, wp.y + kHeaderH), col(rgb(0x19, 0x14, 0x11), 0.55f),
                      10.0f, ImDrawFlags_RoundCornersTop);
    dl->AddRectFilledMultiColor(ImVec2(wp.x + 10, wp.y + kHeaderH - 1.5f), ImVec2(wp.x + ww - 10, wp.y + kHeaderH),
                                col(kEmber, 0.0f), col(kGold, 0.85f), col(kGold, 0.85f), col(kEmber, 0.0f));

    const float frameH = ImGui::GetFrameHeight();
    ImGui::SetCursorPos(ImVec2(kPad, (kHeaderH - frameH) * 0.5f));

    // Emblem + title.
    const float titleY = ImGui::GetCursorScreenPos().y;
    drawEmblem(dl, ImVec2(wp.x + kPad + 10, wp.y + kHeaderH * 0.5f), 9.0f);
    ImGui::Dummy(ImVec2(24, frameH));
    ImGui::SameLine(0, 6);
    ImGui::PushFont(bold);
    const float titleTextY = (kHeaderH - ImGui::GetTextLineHeight()) * 0.5f;
    ImGui::SetCursorPosY(titleTextY);
    ImGui::TextColored(kGold, "Hermes");
    ImGui::SameLine(0, 0);
    ImGui::SetCursorPosY(titleTextY);
    ImGui::TextColored(kText, "Vale");
    ImGui::PopFont();
    (void)titleY;

    // Right-aligned controls: [watch] [bot picker] [opacity] [collapse] [close]
    const float btn = frameH;
    const float gap = 6.0f;
    const float watchW = 68.0f;
    const float pickerW = 130.0f;
    const float rightW = watchW + pickerW + btn * 4 + gap * 5;
    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(ww - kPad - rightW, (kHeaderH - frameH) * 0.5f));

    {
        const ImVec2 wpBtn = ImGui::GetCursorScreenPos();
        const bool pressed = ImGui::InvisibleButton("##watchToggle", ImVec2(watchW, btn));
        const bool hov = ImGui::IsItemHovered();
        if (pressed) {
            app.watchMode = !app.watchMode;
            if (app.watchMode) app.watcher.reset();
        }
        const ImVec4 bg = app.watchMode ? rgb(0x28, 0x24, 0x1a) : kPanel;
        dl->AddRectFilled(wpBtn, ImVec2(wpBtn.x + watchW, wpBtn.y + btn),
                          col(hov ? kPanelHi : bg), 6.0f);
        dl->AddRect(wpBtn, ImVec2(wpBtn.x + watchW, wpBtn.y + btn),
                    col(app.watchMode ? kGold : kLine, app.watchMode ? 0.65f : 0.8f), 6.0f);
        dl->AddCircleFilled(ImVec2(wpBtn.x + 11.0f, wpBtn.y + btn * 0.5f), 3.6f,
                            col(app.watchMode ? kGreen : kMuted));
        const float txY = wpBtn.y + (btn - ImGui::GetTextLineHeight()) * 0.5f;
        dl->AddText(ImVec2(wpBtn.x + 20.0f, txY), col(app.watchMode ? kText : kMuted), "Watch");
        if (hov) {
            ImGui::SetTooltip("Opt-in proactive watcher (%s)\nOff by default; read-only, no automated input.\nAlerts on zone, quest, level, death, and damage spikes",
                              app.watchMode ? "ON" : "OFF");
        }
    }
    ImGui::SameLine(0, gap);

    ImGui::SetNextItemWidth(pickerW);
    const char* current = app.bot().name.c_str();
    if (ImGui::BeginCombo("##bot", current, ImGuiComboFlags_HeightLarge)) {
        for (std::size_t i = 0; i < app.config.bots.size(); ++i) {
            const bool sel = static_cast<int>(i) == app.activeBot;
            const BotProfile& b = app.config.bots[i];
            if (ImGui::Selectable(b.name.c_str(), sel)) app.activeBot = static_cast<int>(i);
            const char* kind = b.kind == BotKind::Demo ? "offline" : b.kind == BotKind::Discord ? "discord" : b.kind == BotKind::OpenAI ? "openai" : "webhook";
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", kind);
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Session bot");

    ImGui::SameLine(0, gap);
    {
        const ImVec2 pBtn = ImGui::GetCursorScreenPos();
        const bool pressed = ImGui::InvisibleButton("##prompts", ImVec2(btn, btn));
        const bool hov = ImGui::IsItemHovered();
        if (hov || app.showPrompts)
            dl->AddRectFilled(pBtn, ImVec2(pBtn.x + btn, pBtn.y + btn), col(hov ? kPanelHi : kPanel), 6.0f);
        const ImVec2 qSz = ImGui::CalcTextSize("?");
        dl->AddText(ImVec2(pBtn.x + (btn - qSz.x) * 0.5f, pBtn.y + (btn - qSz.y) * 0.5f),
                    col(hov || app.showPrompts ? kGold : kMuted), "?");
        if (hov) ImGui::SetTooltip("Grok Bot setup prompts (copy-ready)");
        if (pressed) {
            app.showPrompts = !app.showPrompts;
            if (app.showPrompts) ImGui::OpenPopup("##setupPromptsPopup");
        }
    }
    ImGui::SetNextWindowPos(ImVec2(wp.x + std::max(kPad, ww - 400.0f - kPad), wp.y + kHeaderH + 4));
    ImGui::SetNextWindowSizeConstraints(ImVec2(360.0f, 120.0f), ImVec2(410.0f, 440.0f));
    if (ImGui::BeginPopup("##setupPromptsPopup")) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
        ImGui::TextColored(kGold, "Grok Bot Setup Prompts");
        ImGui::TextDisabled("Paste into your Grok Bot (see docs/setup-prompts.md)");
        ImGui::Separator();
        const double nowSec = static_cast<double>(SDL_GetTicks64()) / 1000.0;
        int idx = 0;
        for (const auto& sp : kSetupPrompts) {
            ImGui::PushID(idx);
            ImGui::TextColored(kText, "%s", sp.title);
            ImGui::SameLine();
            const bool justCopied = (app.copiedPromptIdx == idx && nowSec < app.promptCopiedUntil);
            if (ImGui::SmallButton(justCopied ? "Copied!" : "Copy")) {
                ImGui::SetClipboardText(sp.body);
                app.copiedPromptIdx = idx;
                app.promptCopiedUntil = nowSec + 2.0;
            }
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 360.0f);
            ImGui::TextDisabled("%s", sp.subtitle);
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            ImGui::PopID();
            ++idx;
        }
        ImGui::PopStyleVar();
        if (!app.showPrompts) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else {
        app.showPrompts = false;
    }

    ImGui::SameLine(0, gap);
    if (iconButton("##opacity", Icon::Drop, "Opacity", app.showOpacity)) {
        // Open only on the click itself; reopening every frame would undo
        // ImGui's close-on-outside-click.
        app.showOpacity = !app.showOpacity;
        if (app.showOpacity) ImGui::OpenPopup("##opacityPopup");
    }
    ImGui::SetNextWindowPos(ImVec2(wp.x + ww - kPad - 200, wp.y + kHeaderH + 4));
    if (ImGui::BeginPopup("##opacityPopup")) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
        ImGui::TextDisabled("Background opacity");
        ImGui::SetNextItemWidth(160);
        float pct = app.opacity * 100.0f;
        if (ImGui::SliderFloat("##op", &pct, 20.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
            app.opacity = pct / 100.0f;
            saveDisplaySetting(app, "opacity", static_cast<int>(pct + 0.5f));
        }
        ImGui::TextDisabled("Text");
        ImGui::SetNextItemWidth(160);
        float tpct = app.textBrightness * 100.0f;
        if (ImGui::SliderFloat("##tb", &tpct, 60.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
            app.textBrightness = tpct / 100.0f;
            saveDisplaySetting(app, "text_brightness", static_cast<int>(tpct + 0.5f));
        }
        ImGui::PopStyleVar();
        if (!app.showOpacity) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else {
        app.showOpacity = false;
    }

    ImGui::SameLine(0, gap);
    if (iconButton("##collapse", app.collapsed ? Icon::ChevronDown : Icon::ChevronUp,
                   app.collapsed ? "Expand" : "Collapse")) {
        if (!app.collapsed) {
            SDL_GetWindowSize(app.window, &app.expandedW, &app.expandedH);
            app.collapsed = true;
        } else {
            app.collapsed = false;
            SDL_SetWindowSize(app.window, app.expandedW, app.expandedH);
        }
    }
    ImGui::SameLine(0, gap);
    if (iconButton("##close", Icon::Close, app.watchWow ? "Hide (watcher keeps running)" : "Close")) {
        if (app.watchWow) app.hideRequested = true;
        else app.running = false;
    }
}

void drawContextStrip(App& app) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const float ww = ImGui::GetWindowWidth();
    const float frameH = ImGui::GetFrameHeight();
    const float stripH = frameH + 10.0f;
    const float top = kHeaderH;

    dl->AddRectFilled(ImVec2(wp.x, wp.y + top), ImVec2(wp.x + ww, wp.y + top + stripH),
                      col(rgb(0x16, 0x12, 0x10), 0.45f));

    ImGui::SetCursorPos(ImVec2(kPad, top + 5.0f + (frameH - ImGui::GetTextLineHeight()) * 0.5f));

    // Status dot for the combat log.
    const bool live = app.tail && app.tail->live();
    const bool haveLog = app.tail && app.tail->hasFile();
    const ImVec2 dot(ImGui::GetCursorScreenPos().x + 4, ImGui::GetCursorScreenPos().y + ImGui::GetTextLineHeight() * 0.5f);
    dl->AddCircleFilled(dot, 4.0f, col(live ? kGreen : haveLog ? kGold : kMuted));
    if (live) dl->AddCircle(dot, 7.0f, col(kGreen, 0.35f), 16, 1.2f);
    ImGui::Dummy(ImVec2(12, 1));
    ImGui::SameLine(0, 4);

    // Candidate left texts, most detailed first; the first that fits is drawn.
    std::vector<std::string> lefts;
    if (app.hasSnapshot) {
        const Snapshot& s = app.tracker.view().valid ? app.tracker.view() : app.snapshot;   // live state beats the saved file
        const std::string who = (s.name.empty() ? "?" : s.name) + "  \xC2\xB7  Lv " + std::to_string(s.level) + " " + s.klass;
        const std::string place = s.subzone.empty() ? s.zone : s.subzone;
        const std::string quests = std::to_string(s.quests.size()) + (s.quests.size() == 1 ? " quest" : " quests");
        lefts = {who + "  \xC2\xB7  " + place + "  \xC2\xB7  " + quests, who + "  \xC2\xB7  " + quests, who, s.name};
    } else if (!app.foreverDir.empty()) {
        lefts = {"No addon snapshot yet  \xC2\xB7  /reload in game", "No addon snapshot yet"};
    } else {
        lefts = {"WoW Forever not found  \xC2\xB7  set HV_WOW_ROOT", "WoW Forever not found"};
    }
    // Right-hand combat-log status, long form first.
    const std::vector<std::string> rights = live ? std::vector<std::string>{"combat log live", "log live"}
                                           : haveLog ? std::vector<std::string>{"combat log idle", "log idle"}
                                                     : std::vector<std::string>{"no combat log", "no log"};
    const float leftX = ImGui::GetCursorScreenPos().x;
    const float rightLimit = wp.x + ww - kPad - frameH - 4.0f;
    std::string left = lefts.back();
    std::string right = rights.back();
    bool fitted = false;
    for (const auto& r : rights) {
        const float edge = rightLimit - ImGui::CalcTextSize(r.c_str()).x - 8.0f;
        for (const auto& l : lefts) {
            if (ImGui::CalcTextSize(l.c_str()).x <= edge - leftX) { left = l; right = r; fitted = true; break; }
        }
        if (fitted) break;
    }
    const float rightW = ImGui::CalcTextSize(right.c_str()).x;
    const float rightEdge = rightLimit - rightW - 10.0f;
    const float avail = rightEdge - leftX;

    // Clip the left text if the window is narrow.
    ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                        ImVec2(ImGui::GetCursorScreenPos().x + std::max(20.0f, avail), wp.y + top + stripH), true);
    ImGui::TextColored(app.hasSnapshot ? kText : kMuted, "%s", left.c_str());
    ImGui::PopClipRect();

    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(ww - kPad - frameH - 8 - rightW, top + 5.0f + (frameH - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextColored(live ? kGreen : kMuted, "%s", right.c_str());
    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(ww - kPad - frameH, top + 5.0f));
    if (iconButton("##ctx", app.contextOpen ? Icon::ChevronUp : Icon::ChevronDown, "Quest log and recent combat",
                   app.contextOpen))
        app.contextOpen = !app.contextOpen;

    ImGui::SetCursorPosY(top + stripH);
}

void drawContextDetails(App& app) {
    if (!app.contextOpen || app.collapsed) return;
    const float ww = ImGui::GetWindowWidth();
    ImGui::SetCursorPosX(kPad);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, col(kPanel, 0.55f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
    ImGui::BeginChild("##ctxDetails", ImVec2(ww - kPad * 2, app.tracker.summary().empty() && app.tracker.view().quests.empty() ? 150 : 230), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_AlwaysUseWindowPadding);

    ImGui::TextColored(kGold, "Quest log");
    const auto& quests = app.tracker.view().quests;
    if (!quests.empty()) {
        for (const auto& q : quests) {
            ImGui::Bullet();
            ImGui::SameLine(0, 4);
            ImGui::TextColored(q.complete ? kGreen : kText, "%s", q.title.c_str());
            if (q.level) {
                ImGui::SameLine(0, 6);
                ImGui::TextDisabled("L%d", q.level);
            }
            if (q.complete) {
                ImGui::SameLine(0, 6);
                ImGui::TextColored(kGreen, "complete");
            }
            const std::string progress = q.complete ? q.turnIn : questProgress(q);
            if (!progress.empty()) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(kMuted, "    %s", progress.c_str());
                ImGui::PopTextWrapPos();
            }
        }
    } else {
        ImGui::TextDisabled(app.hasSnapshot ? "No active quests." : "No snapshot yet.");
    }
    if (app.hasSnapshot) {
        const Snapshot& s = app.snapshot;
        std::string meta = "Snapshot " + app.snapshotAge;
        if (s.hasCoords) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "  ·  %.1f, %.1f", s.x, s.y);
            meta += buf;
        }
        if (s.hasBags) meta += "  ·  bags " + std::to_string(s.bagUsed) + "/" + std::to_string(s.bagSlots) +
                               "  ·  " + formatMoney(s.money);
        ImGui::TextDisabled("%s", meta.c_str());
    }

    ImGui::Spacing();
    ImGui::TextColored(kGold, "Recent combat");
    const std::string summary = app.tracker.summary();
    if (!summary.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(kText, "%s", summary.c_str());
        ImGui::PopTextWrapPos();
    } else if (app.tail && !app.tail->recent().empty()) {
        const auto& ring = app.tail->recent();
        const std::size_t n = ring.size();
        for (std::size_t i = n > 6 ? n - 6 : 0; i < n; ++i) {
            const auto& e = ring[i];
            std::string line = e.time + "  " + e.event;
            if (!e.source.empty()) line += "  " + e.source;
            if (!e.dest.empty() && e.dest != e.source) line += "  >  " + e.dest;
            ImGui::TextColored(kMuted, "%s", line.c_str());
        }
    } else {
        ImGui::TextDisabled(app.tail && app.tail->hasFile() ? "No events yet." : "Combat logging is off (/hv log on).");
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

std::string firstHttpUrl(const std::string& s) {
    const auto pos = s.find("https://");
    if (pos == std::string::npos) return {};
    std::size_t end = pos;
    while (end < s.size() && !std::isspace(static_cast<unsigned char>(s[end])) &&
           s[end] != ')' && s[end] != ']' && s[end] != '"' && s[end] != '<') {
        ++end;
    }
    return s.substr(pos, end - pos);
}

void drawAlertCard(const ChatEntry& e, int idx, float rowW, std::string& pendingAsk) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float askW = 68.0f;
    const float textW = std::max(80.0f, rowW - askW - 32.0f);

    const std::string headline = (e.badge.empty() ? std::string() : ("[" + e.badge + "] ")) + e.speaker;
    const ImVec2 hSz = ImGui::CalcTextSize(headline.c_str(), nullptr, false, textW);
    const ImVec2 dSz = e.text.empty() ? ImVec2(0, 0)
                                      : ImGui::CalcTextSize(e.text.c_str(), nullptr, false, textW);
    const float cardH = std::max(44.0f, hSz.y + (e.text.empty() ? 0.0f : dSz.y + 3.0f) + 16.0f);

    dl->AddRectFilled(p, ImVec2(p.x + rowW, p.y + cardH), col(rgb(0x22, 0x1b, 0x15), 0.92f), 8.0f);
    dl->AddRect(p, ImVec2(p.x + rowW, p.y + cardH), col(kGold, 0.45f), 8.0f);
    dl->AddRectFilled(ImVec2(p.x, p.y + 4.0f), ImVec2(p.x + 3.5f, p.y + cardH - 4.0f), col(kEmber, 0.95f), 2.0f);

    ImGui::SetCursorScreenPos(ImVec2(p.x + 12.0f, p.y + 8.0f));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + textW);
    ImGui::TextColored(kGold, "%s", headline.c_str());
    if (!e.text.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(p.x + 12.0f, p.y + 8.0f + hSz.y + 3.0f));
        ImGui::TextColored(kMuted, "%s", e.text.c_str());
    }
    ImGui::PopTextWrapPos();

    if (!e.askPrompt.empty()) {
        const float btnH = ImGui::GetFrameHeight();
        ImGui::SetCursorScreenPos(ImVec2(p.x + rowW - askW - 8.0f, p.y + (cardH - btnH) * 0.5f));
        ImGui::PushID(idx);
        ImGui::PushStyleColor(ImGuiCol_Button, rgb(0x4b, 0x32, 0x19));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0x64, 0x42, 0x20));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0x7c, 0x50, 0x24));
        ImGui::PushStyleColor(ImGuiCol_Text, kGold);
        if (ImGui::Button("Ask Bot", ImVec2(askW, 0))) pendingAsk = e.askPrompt;
        ImGui::PopStyleColor(4);
        ImGui::PopID();
    }

    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + cardH));
    ImGui::Dummy(ImVec2(rowW, 0));
}

void drawBubble(const ChatEntry& e, int idx, float maxWidth, double nowSeconds, double& copiedUntil) {
    const bool user = e.who == ChatEntry::Who::User;
    const float wrap = maxWidth - 24.0f;
    std::string pendingText;
    if (e.pending) {
        const int elapsed = e.pendingSince > 0.0 ? std::max(0, static_cast<int>(nowSeconds - e.pendingSince)) : 0;
        const int dots = (static_cast<int>(nowSeconds * 2.0) % 3) + 1;
        pendingText = "Waiting for " + (e.speaker.empty() ? std::string("bot") : e.speaker) +
                      std::string(static_cast<std::size_t>(dots), '.');
        if (elapsed > 0) pendingText += " (" + std::to_string(elapsed) + "s)";
    }
    const char* text = e.pending ? pendingText.c_str() : e.text.c_str();

    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    const ImVec2 textSize = ImGui::CalcTextSize(text, nullptr, false, wrap);
    ImGui::PopTextWrapPos();
    const float bubbleW = std::min(maxWidth, textSize.x + 24.0f);
    const float lineH = ImGui::GetTextLineHeight();
    const std::string url = (!user && !e.pending) ? firstHttpUrl(e.text) : std::string();
    const float extraH = url.empty() ? 0.0f : (ImGui::GetFrameHeight() + 4.0f);
    const float bubbleH = textSize.y + 16.0f + extraH;

    const float startX = ImGui::GetCursorPosX();
    const float rowW = ImGui::GetContentRegionAvail().x;
    if (user) ImGui::SetCursorPosX(startX + rowW - bubbleW - 4.0f);

    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 fill = user ? rgb(0x3b, 0x2a, 0x1a) : e.who == ChatEntry::Who::Note ? rgb(0x2a, 0x1c, 0x18) : kPanel;
    dl->AddRectFilled(p, ImVec2(p.x + bubbleW, p.y + bubbleH), col(fill, user ? 0.95f : 0.85f), 9.0f);
    dl->AddRect(p, ImVec2(p.x + bubbleW, p.y + bubbleH),
                col(user ? kEmber : kLine, user ? 0.55f : 0.9f), 9.0f);

    ImGui::SetCursorScreenPos(ImVec2(p.x + 12.0f, p.y + 8.0f));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextColored(e.pending ? kMuted : kText, "%s", text);
    ImGui::PopTextWrapPos();

    if (!url.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(p.x + 12.0f, p.y + 10.0f + textSize.y));
        ImGui::PushID(idx);
        ImGui::PushStyleColor(ImGuiCol_Button, rgb(0x2c, 0x23, 0x1b));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0x41, 0x31, 0x22));
        ImGui::PushStyleColor(ImGuiCol_Text, kGold);
        if (ImGui::SmallButton("Copy URL")) {
            SDL_SetClipboardText(url.c_str());
            copiedUntil = nowSeconds + 2.0;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", url.c_str());
        ImGui::PopStyleColor(3);
        ImGui::PopID();
    }

    ImGui::SetCursorScreenPos(ImVec2(startX, p.y + bubbleH));
    ImGui::Dummy(ImVec2(rowW, 0));
    (void)lineH;
}

ImVec4 verdictColor(Verdict v) {
    return v == Verdict::Wrong ? rgb(0xe8, 0x5d, 0x55) : v == Verdict::Minor ? rgb(0xf0, 0xb0, 0x40) : kGreen;
}

// Small reviewer badge beside the speaker: a quiet check, or MINOR / WRONG.
void drawVerdict(Verdict v) {
    if (v == Verdict::None) return;
    ImGui::SameLine(0, 10);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetTextLineHeight();
    const ImVec4 c = verdictColor(v);
    if (v == Verdict::Ok) {
        const ImVec2 pts[] = {{p.x + 1, p.y + h * 0.52f}, {p.x + h * 0.25f + 1, p.y + h * 0.75f}, {p.x + h * 0.7f, p.y + h * 0.28f}};
        dl->AddPolyline(pts, 3, col(c, 0.6f), 0, 1.6f);
        ImGui::Dummy(ImVec2(h * 0.8f, h));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reviewed: OK");
        return;
    }
    const char* t = verdictName(v);
    const float w = ImGui::CalcTextSize(t).x + 12;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), col(c, 0.18f), 4.0f);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), col(c, 0.8f), 4.0f);
    dl->AddText(ImVec2(p.x + 6, p.y), col(c), t);
    ImGui::Dummy(ImVec2(w, h));
}

void drawChat(App& app, float bottomReserve, double nowSeconds) {
    const float ww = ImGui::GetWindowWidth();
    const float availH = ImGui::GetWindowHeight() - ImGui::GetCursorPosY() - bottomReserve;
    ImGui::SetCursorPosX(kPad);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 8));
    ImGui::BeginChild("##chat", ImVec2(ww - kPad * 2, std::max(40.0f, availH)), ImGuiChildFlags_None,
                      ImGuiWindowFlags_AlwaysUseWindowPadding);

    const float rowAvail = ImGui::GetContentRegionAvail().x;
    const float maxWidth = std::min(rowAvail * 0.86f, 520.0f);
    std::string pendingAsk;
    for (std::size_t i = 0; i < app.chat.size(); ++i) {
        const auto& e = app.chat[i];
        if (e.who == ChatEntry::Who::Alert) {
            drawAlertCard(e, static_cast<int>(i), rowAvail - 4.0f, pendingAsk);
            ImGui::Dummy(ImVec2(0, 5));
            continue;
        }
        const bool user = e.who == ChatEntry::Who::User;
        const float labelW = ImGui::CalcTextSize(e.speaker.c_str()).x;
        if (user) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - labelW - 6);
        else ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6);
        ImGui::TextColored(user ? kMuted : kGold, "%s", e.speaker.c_str());
        drawVerdict(e.verdict);
        drawBubble(e, static_cast<int>(i), maxWidth, nowSeconds, app.copiedUntil);
        if (!e.correction.empty()) {
            const float x0 = ImGui::GetCursorPosX();
            ImGui::SetCursorPosX(x0 + 12);
            ImGui::PushTextWrapPos(x0 + maxWidth - 12);
            ImGui::TextColored(verdictColor(e.verdict), "%s", e.correction.c_str());
            ImGui::PopTextWrapPos();
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x - 7, a.y), ImVec2(a.x - 7, b.y), col(verdictColor(e.verdict)), 2.0f);
        }
        ImGui::Dummy(ImVec2(0, 4));
    }
    if (nowSeconds < app.copiedUntil) {
        ImGui::TextColored(kGreen, "  Copied URL to clipboard.");
    }
    if (!pendingAsk.empty()) submit(app, pendingAsk);
    if (app.chat.empty()) {
        ImGui::Dummy(ImVec2(0, 12));
        ImGui::TextDisabled("Ask about quests, mobs, or the Auction House.");
    }
    if (app.scrollToBottom) {
        ImGui::SetScrollHereY(1.0f);
        app.scrollToBottom = false;
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

void drawInput(App& app) {
    const float ww = ImGui::GetWindowWidth();
    const float wh = ImGui::GetWindowHeight();
    const float frameH = ImGui::GetFrameHeight();
    const float barH = frameH + 18.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddLine(ImVec2(wp.x + kPad, wp.y + wh - barH), ImVec2(wp.x + ww - kPad, wp.y + wh - barH), col(kLine, 0.8f));

    const float sendW = 64.0f;
    ImGui::SetCursorPos(ImVec2(kPad, wh - barH + 9.0f));
    ImGui::SetNextItemWidth(ww - kPad * 2 - sendW - 8.0f);
    if (app.focusInput) {
        ImGui::SetKeyboardFocusHere();
        app.focusInput = false;
    }
    bool send = ImGui::InputTextWithHint("##ask", "Ask a question or /wowhead, /ah, /quest, /help...", app.input, sizeof app.input,
                                         ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0, 8);
    ImGui::PushStyleColor(ImGuiCol_Button, rgb(0x1f, 0x4a, 0x41));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0x2a, 0x62, 0x55));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0x34, 0x73, 0x64));
    ImGui::PushStyleColor(ImGuiCol_Text, kGold);
    if (ImGui::Button("Send", ImVec2(sendW, 0))) send = true;
    ImGui::PopStyleColor(4);
    if (send) {
        submit(app, app.input);
        app.input[0] = '\0';
        app.focusInput = true;
    }
}

void drawResizeGrip(App& app) {
    if (app.collapsed) return;
    const ImVec2 wp = ImGui::GetWindowPos();
    const float ww = ImGui::GetWindowWidth();
    const float wh = ImGui::GetWindowHeight();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 c = col(kMuted, 0.7f);
    for (int i = 0; i < 3; ++i) {
        const float o = 5.0f + i * 4.0f;
        dl->AddLine(ImVec2(wp.x + ww - o, wp.y + wh - 4), ImVec2(wp.x + ww - 4, wp.y + wh - o), c, 1.2f);
    }
}


#if defined(__linux__)
#include <SDL_syswm.h>
#include <dlfcn.h>
#endif

// Ask the X11 window manager to activate the HUD, so typing goes to its input
// box right after the hotkey. SDL_RaiseWindow alone may not take focus from a
// fullscreen game. Uses libX11 via dlopen; does nothing elsewhere.
void activateX11Window(SDL_Window* win) {
#if defined(__linux__)
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_X11) return;
    struct ClientMsg {
        int type; unsigned long serial; int send_event; void* display;
        unsigned long window; unsigned long message_type; int format; long data[5];
    };
    union Event { int type; ClientMsg xclient; long pad[24]; };
    void* lib = dlopen("libX11.so.6", RTLD_LAZY);
    if (!lib) return;
    auto root_fn = reinterpret_cast<unsigned long (*)(void*)>(dlsym(lib, "XDefaultRootWindow"));
    auto atom_fn = reinterpret_cast<unsigned long (*)(void*, const char*, int)>(dlsym(lib, "XInternAtom"));
    auto send_fn = reinterpret_cast<int (*)(void*, unsigned long, int, long, Event*)>(dlsym(lib, "XSendEvent"));
    auto flush_fn = reinterpret_cast<int (*)(void*)>(dlsym(lib, "XFlush"));
    if (root_fn && atom_fn && send_fn && flush_fn) {
        void* dpy = info.info.x11.display;
        const unsigned long root = root_fn(dpy);
        Event ev{};
        ev.xclient.type = 33;  // ClientMessage
        ev.xclient.display = dpy;
        ev.xclient.window = info.info.x11.window;
        ev.xclient.message_type = atom_fn(dpy, "_NET_ACTIVE_WINDOW", 0);
        ev.xclient.format = 32;
        ev.xclient.data[0] = 1;  // source: application
        ev.xclient.data[1] = 0;  // CurrentTime
        send_fn(dpy, root, 0, (1L << 20) | (1L << 19), &ev);
        flush_fn(dpy);
    }
    dlclose(lib);
#else
    (void)win;
#endif
}

void drawDockFrame(App& app, ImFont* bold, double nowSeconds) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.09f, 0.80f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f);
    ImGui::Begin("##docked_answers", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoInputs);

    // Compact WoW-chat-style header line.
    const bool busy = app.worker && app.worker->busy();
    std::string activeSpeaker = app.bot().name;
    for (auto it = app.chat.rbegin(); it != app.chat.rend(); ++it) {
        if (it->fromGame && it->who == ChatEntry::Who::Bot) {
            activeSpeaker = it->speaker;
            break;
        }
    }
    if (bold) ImGui::PushFont(bold);
    ImGui::TextColored(ImVec4(0.85f, 0.65f, 0.34f, 1.0f), "%s", activeSpeaker.c_str());
    if (bold) ImGui::PopFont();
    ImGui::SameLine();
    if (busy) {
        static const char* kDots[] = {".", "..", "..."};
        const int idx = static_cast<int>(nowSeconds * 2.5) % 3;
        ImGui::TextColored(ImVec4(0.75f, 0.72f, 0.65f, 0.90f), " thinking%s", kDots[idx]);
    } else {
        ImGui::TextColored(ImVec4(0.55f, 0.78f, 0.58f, 0.85f), " live");
    }
    ImGui::Separator();

    ImGui::BeginChild("##dock_scroll", ImVec2(0, 0), false, ImGuiWindowFlags_NoInputs);
    ImGui::PushTextWrapPos(0.0f);
    int shown = 0;
    for (const auto& e : app.chat) {
        if (!e.fromGame) continue;
        ++shown;
        if (e.who == ChatEntry::Who::User) {
            ImGui::TextColored(ImVec4(0.82f, 0.69f, 0.44f, 0.95f), "You: %s", e.text.c_str());
        } else if (e.pending) {
            const int secs = std::max(0, static_cast<int>(nowSeconds - e.pendingSince));
            ImGui::TextColored(ImVec4(0.78f, 0.75f, 0.70f, 0.90f), "%s: Waiting for reply (%ds)...",
                               e.speaker.c_str(), secs);
            ImGui::Spacing();
        } else {
            const ImVec4 colText = (e.who == ChatEntry::Who::Note)
                                       ? ImVec4(0.95f, 0.55f, 0.45f, 0.95f)
                                       : ImVec4(0.95f, 0.93f, 0.89f, 0.98f);
            ImGui::TextColored(colText, "%s", e.text.c_str());
            if (e.dockCorrection) ImGui::TextColored(verdictColor(e.verdict), "%s", e.correction.c_str());
            ImGui::Spacing();
        }
    }
    if (shown == 0) {
        const auto& recs = app.answersStore.records();
        const std::size_t start = recs.size() > 3 ? recs.size() - 3 : 0;
        for (std::size_t i = start; i < recs.size(); ++i) {
            const auto& r = recs[i];
            ImGui::TextColored(ImVec4(0.82f, 0.69f, 0.44f, 0.95f), "You: %s", r.question.c_str());
            ImGui::TextColored(ImVec4(0.95f, 0.93f, 0.89f, 0.98f), "%s", r.answer.c_str());
            ImGui::Spacing();
        }
    }
    ImGui::PopTextWrapPos();
    if (app.dockScrollToBottom) {
        ImGui::SetScrollHereY(1.0f);
        app.dockScrollToBottom = false;
    }
    ImGui::EndChild();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRect(wp, ImVec2(wp.x + ImGui::GetWindowWidth() - 1, wp.y + ImGui::GetWindowHeight() - 1),
                IM_COL32(216, 166, 87, 95), 4.0f, 0, 1.0f);
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}


void drawFrame(App& app, ImFont* bold, double nowSeconds) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##hud", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse);

    drawHeader(app, bold);
    drawContextStrip(app);
    if (!app.collapsed) {
        ImGui::Dummy(ImVec2(0, 2));
        drawContextDetails(app);
        const float frameH = ImGui::GetFrameHeight();
        drawChat(app, frameH + 18.0f + 4.0f, nowSeconds);
        drawInput(app);
        drawResizeGrip(app);
    }

    // Thin outer border to define the glass edge.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRect(wp, ImVec2(wp.x + ImGui::GetWindowWidth() - 1, wp.y + ImGui::GetWindowHeight() - 1),
                col(kLine, 0.9f), 10.0f, 0, 1.0f);

    // Dragging by the header: start when the header is clicked on empty space.
    const bool overHeader = ImGui::IsWindowHovered() && ImGui::GetMousePos().y < wp.y + kHeaderH;
    if (overHeader && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered() &&
        !ImGui::IsPopupOpen("##opacityPopup")) {
        int wx, wy, mx, my;
        SDL_GetWindowPosition(app.window, &wx, &wy);
        SDL_GetGlobalMouseState(&mx, &my);
        app.dragging = true;
        app.dragDX = mx - wx;
        app.dragDY = my - wy;
    }
    ImGui::End();

    if (app.dragging) {
        if (!(SDL_GetGlobalMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK)) {
            app.dragging = false;
        } else {
            int mx, my;
            SDL_GetGlobalMouseState(&mx, &my);
            SDL_SetWindowPosition(app.window, mx - app.dragDX, my - app.dragDY);
        }
    }
}

SDL_HitTestResult SDLCALL hitTest(SDL_Window* win, const SDL_Point* p, void*) {
    int w, h;
    SDL_GetWindowSize(win, &w, &h);
    const int b = 6;
    const bool l = p->x < b, r = p->x >= w - b, t = p->y < b, bt = p->y >= h - b;
    if (t && l) return SDL_HITTEST_RESIZE_TOPLEFT;
    if (t && r) return SDL_HITTEST_RESIZE_TOPRIGHT;
    if (bt && l) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    if (bt && r) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    if (t) return SDL_HITTEST_RESIZE_TOP;
    if (bt) return SDL_HITTEST_RESIZE_BOTTOM;
    if (l) return SDL_HITTEST_RESIZE_LEFT;
    if (r) return SDL_HITTEST_RESIZE_RIGHT;
    return SDL_HITTEST_NORMAL;
}

}  // namespace

int runHud(const HudOptions& opts) {
    App app;
    app.opts = opts;

    // Config.
    {
        const fs::path cfgPath = findConfigFile(opts.configPath, opts.exeDir);
        if (!cfgPath.empty()) {
            std::string err;
            if (!loadAppConfig(cfgPath, app.config, err))
                std::fprintf(stderr, "config: %s\n", err.c_str());
            app.configSource = cfgPath.string();
        }
        finalizeConfig(app.config);
        app.opacity = std::clamp(app.config.opacity, 0.20f, 1.0f);
        app.textBrightness = std::clamp(app.config.textBrightness, 0.60f, 1.0f);
        app.watchMode = app.config.watchMode;
        for (std::size_t i = 0; i < app.config.bots.size(); ++i)
            if (app.config.bots[i].id == app.config.activeBot) app.activeBot = static_cast<int>(i);
    }

    fs::path demoRoot;
    if (opts.demoState) {
        demoRoot = writeDemoRoot();
        app.opts.wowRoot = demoRoot.string();
        // The demo showcases the opt-in Watch alert card, so turn Watch on for
        // this session only. Normal launches keep Watch off unless enabled.
        app.watchMode = true;
    }

#if defined(__linux__)
    preferArgbVisual();
    // GLX on some servers (Xvnc) rejects MIT-SHM presents for 32-bit windows.
    // EGL presents them correctly. Keep GLX only if the user forces it off.
    if (!SDL_getenv("SDL_VIDEO_X11_FORCE_EGL")) SDL_SetHint(SDL_HINT_VIDEO_X11_FORCE_EGL, "1");
#endif
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);

    const int winW = 560, winH = 660;
    Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_BORDERLESS | SDL_WINDOW_RESIZABLE |
                   SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_ALLOW_HIGHDPI;
    app.watchWow = opts.watchWow;
    if (opts.watchWow) flags |= SDL_WINDOW_HIDDEN;
    app.window = SDL_CreateWindow("HermesVale",
                                  opts.windowX >= 0 ? opts.windowX : SDL_WINDOWPOS_CENTERED,
                                  opts.windowY >= 0 ? opts.windowY : SDL_WINDOWPOS_CENTERED,
                                  winW, winH, flags);
    if (!app.window) {
        std::fprintf(stderr, "window creation failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    setAppIcon(app.window);
    SDL_SetWindowMinimumSize(app.window, 440, 120);
    SDL_SetWindowHitTest(app.window, hitTest, nullptr);
    app.expandedW = winW;
    app.expandedH = winH;

    SDL_GLContext gl = SDL_GL_CreateContext(app.window);
    if (!gl) {
        std::fprintf(stderr, "OpenGL context failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(app.window);
        SDL_Quit();
        return 1;
    }
    SDL_GL_MakeCurrent(app.window, gl);
    SDL_GL_SetSwapInterval(1);

    IMGUI_CHECKVERSION();
    app.mainImGui = ImGui::CreateContext();
    ImGui::SetCurrentContext(app.mainImGui);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
    {
        const std::string fr = findFont(false);
        const std::string fb = findFont(true);
        ImFontConfig fc;
        fc.OversampleH = 2;
        if (!fr.empty()) regular = io.Fonts->AddFontFromFileTTF(fr.c_str(), 16.0f, &fc);
        if (!regular) regular = io.Fonts->AddFontDefault();
        if (!fb.empty()) bold = io.Fonts->AddFontFromFileTTF(fb.c_str(), 17.0f, &fc);
        if (!bold) bold = regular;
    }

    ImGui_ImplSDL2_InitForOpenGL(app.window, gl);
    ImGui_ImplOpenGL3_Init("#version 130");

    // Second borderless, always-on-top, click-through window for docked answers.
    const Uint32 dockFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP |
                             SDL_WINDOW_SKIP_TASKBAR | SDL_WINDOW_HIDDEN;
    app.dockWindow = SDL_CreateWindow("HermesVale Dock", 0, 0, 320, 180, dockFlags);
    if (app.dockWindow) {
        makeWindowClickThrough(app.dockWindow);
        SDL_GL_MakeCurrent(app.dockWindow, gl);
        app.dockImGui = ImGui::CreateContext();
        ImGui::SetCurrentContext(app.dockImGui);
        ImGuiIO& dio = ImGui::GetIO();
        dio.IniFilename = nullptr;
        {
            const std::string fr = findFont(false);
            const std::string fb = findFont(true);
            ImFontConfig fc;
            fc.OversampleH = 2;
            if (!fr.empty()) app.dockRegular = dio.Fonts->AddFontFromFileTTF(fr.c_str(), 14.5f, &fc);
            if (!app.dockRegular) app.dockRegular = dio.Fonts->AddFontDefault();
            if (!fb.empty()) app.dockBold = dio.Fonts->AddFontFromFileTTF(fb.c_str(), 15.0f, &fc);
            if (!app.dockBold) app.dockBold = app.dockRegular;
        }
        ImGui_ImplSDL2_InitForOpenGL(app.dockWindow, gl);
        ImGui_ImplOpenGL3_Init("#version 130");
        SDL_GL_MakeCurrent(app.window, gl);
        ImGui::SetCurrentContext(app.mainImGui);
    }

    app.worker = std::make_unique<BotWorker>();
    refreshSources(app, true, 0.0);

    if (opts.demoState) {
        app.chat.push_back({ChatEntry::Who::User, "You", "/quest", false, 0, {}, {}});
        app.chat.push_back({ChatEntry::Who::Bot, "Overlay", formatQuestSummary(currentContext(app)), false, 0, {}, {}});
        app.chat.push_back({ChatEntry::Who::User, "You", "Hey, where's Mankrik's wife?", false, 0, {}, {}});
        app.chat.push_back({ChatEntry::Who::Bot, app.bot().name, demoAnswer("Hey, where's Mankrik's wife?", currentContext(app)), false, 0, {}, {}});
        app.chat.push_back({ChatEntry::Who::Alert, "Quest accepted: Lost in Battle",
                            "Level 25 quest in The Barrens", false, 0, "Quest",
                            "I just accepted the quest \"Lost in Battle\". Where should I go?"});
    } else {
        std::string hello = app.bot().kind == BotKind::Demo
                                ? "Demo / Offline mode. Ask a question or try /help, /wowhead, /ah, /quest, /combat."
                                : "Ready. Questions go to " + app.bot().name + " with live context. Try /help for commands.";
        app.chat.push_back({ChatEntry::Who::Bot, app.bot().name, hello, false, 0, {}, {}});
    }

    // Show/hide hotkey and the --toggle channel.
    std::atomic<int> toggleRequests{0};
    HotkeySpec hotkey;
    {
        std::string wanted = !opts.hotkey.empty() ? opts.hotkey
                             : !app.config.hudHotkey.empty() ? app.config.hudHotkey
                                                             : kDefaultHotkey;
        std::string err;
        if (!parseHotkey(wanted, hotkey, err)) {
            std::cerr << "hotkey: " << err << "; using " << kDefaultHotkey << "\n";
            parseHotkey(kDefaultHotkey, hotkey, err);
        }
    }
    ToggleServer toggleServer;
    {
        std::string detail;
        if (!toggleServer.start(&toggleRequests, detail) && opts.watchWow) {
            std::cerr << "watch-wow: " << detail << "; exiting\n";
            toggleServer.stop();
            ImGui_ImplOpenGL3_Shutdown();
            ImGui_ImplSDL2_Shutdown();
            ImGui::DestroyContext();
            SDL_GL_DeleteContext(gl);
            SDL_DestroyWindow(app.window);
            SDL_Quit();
            return 0;
        }
    }
    HotkeyListener hotkeys;
    const HotkeyStatus hk = hotkeys.start(hotkey, &toggleRequests);
    std::cout << "hotkey: " << hk.detail << " [" << hotkeyBackendName(hk.backend) << "]" << std::endl;

    int seenToggles = 0;
    auto setVisible = [&](bool show) {
        if (show == app.visible) return;
        app.visible = show;
        if (show) {
            SDL_ShowWindow(app.window);
            SDL_RaiseWindow(app.window);
            activateX11Window(app.window);
            // Ready to type: expand if collapsed and put the caret in the input.
            if (app.collapsed) {
                app.collapsed = false;
                SDL_SetWindowSize(app.window, app.expandedW, app.expandedH);
            }
            app.focusInput = true;
        } else {
            SDL_HideWindow(app.window);
            restoreX11FocusIfNone(app.window);
        }
        std::cout << "hud: " << (show ? "shown" : "hidden") << std::endl;
    };
    if (!opts.demoState) app.monitor.reset(Monitor::start(app.config.monitor));
    app.worker->setMonitor(app.monitor.get());
    double lastWowCheck = -10.0;
    bool wowSeen = false;
    if (opts.watchWow) {
        app.visible = false;
        app.wowRunning = wowIsRunning();
        wowSeen = app.wowRunning;
        std::cout << "watch-wow: waiting" << (app.wowRunning ? " (WoW is running; HUD hidden until " + hotkey.display + ")"
                                                             : " for WoW to start")
                  << std::endl;
        if (app.monitor && app.wowRunning) app.monitor->notice(app.bot().name + " session started");
    }

    const auto startTime = Clock::now();

    bool wasCollapsed = false;
    int frame = 0;

    while (app.running) {
        SDL_Event e;
        const bool busy = app.worker->busy();
        const int waitMs = busy ? 16 : 100;
        if (frame == 0 ? SDL_PollEvent(&e) : SDL_WaitEventTimeout(&e, waitMs)) {
            do {
                ImGui_ImplSDL2_ProcessEvent(&e);
                if (e.type == SDL_QUIT) app.running = false;
                if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE &&
                    e.window.windowID == SDL_GetWindowID(app.window))
                    app.running = false;
                if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE && !io.WantTextInput) {
                    if (app.watchWow) app.hideRequested = true;
                    else app.running = false;
                }
            } while (SDL_PollEvent(&e));
        }
        ++frame;

        const double elapsed = std::chrono::duration<double>(Clock::now() - startTime).count();
        if (opts.exitAfterSeconds > 0 && elapsed >= opts.exitAfterSeconds) app.running = false;

        const int toggles = toggleRequests.load();
        if (toggles != seenToggles) {
            seenToggles = toggles;
            setVisible(!app.visible);
        }
        if (app.hideRequested) {
            app.hideRequested = false;
            setVisible(false);
        }
        if (opts.watchWow && elapsed - lastWowCheck >= 1.0) {
            lastWowCheck = elapsed;
            const bool now = wowIsRunning();
            if (now != app.wowRunning) {
                app.wowRunning = now;
                if (now) {
                    wowSeen = true;
                    if (app.monitor) app.monitor->notice(app.bot().name + " session started");
                    std::cout << "watch-wow: WoW started; HUD stays hidden until " << hotkey.display << std::endl;
                } else {
                    std::cout << "watch-wow: WoW exited; hiding HUD" << std::endl;
                    refreshSources(app, false, elapsed);
                    finishSession(app);
                    if (app.monitor) app.endNotice = app.bot().name + " session ended";   // after the debrief
                    setVisible(false);
                }
            }
        }
        (void)wowSeen;

        if (elapsed - app.lastPoll > 1.0) {
            app.lastPoll = elapsed;
            refreshSources(app, false, elapsed);
        }
        pollGameChat(app);
        if (app.showForGameQuestion) {
            app.showForGameQuestion = false;
            if (!app.visible) setVisible(true);
        }
        collectReplies(app);

        // Collapsed: shrink to header + context strip.
        if (app.collapsed != wasCollapsed) {
            if (app.collapsed) {
                const float scale = io.DisplayFramebufferScale.y > 0 ? 1.0f : 1.0f;
                SDL_SetWindowSize(app.window, app.expandedW,
                                  static_cast<int>((kHeaderH + ImGui::GetFrameHeight() + 10.0f) * scale));
            }
            wasCollapsed = app.collapsed;
        }

        // Update docked click-through answer box over the in-game panel.
        if (app.dockWindow) {
            const bool hasDockedContent = app.gameQuestionSeen || !app.answersStore.records().empty();
            const bool wantDock = app.dockEnabled && app.dockPanelOpen && app.dockRect.valid &&
                                  hasDockedContent && !app.visible;
            if (wantDock || app.dockVisible) {
                if (elapsed - app.lastDockPoll >= 0.20) {
                    app.lastDockPoll = elapsed;
                    app.dockWow = queryWowWindow(nativeWindowId(app.window), nativeWindowId(app.dockWindow));
                }
            }
            const bool shouldShowDock = wantDock && app.dockWow.found && app.dockWow.visible && app.dockWow.focused;
            if (shouldShowDock) {
                const ScreenRect r = computeDockedRect(app.dockWow.client, app.dockRect,
                                                       app.dockOffsetX, app.dockOffsetY);
                if (r.valid()) {
                    if (!app.dockVisible || r != app.dockLastRect) {
                        SDL_SetWindowPosition(app.dockWindow, r.x, r.y);
                        SDL_SetWindowSize(app.dockWindow, r.w, r.h);
                        app.dockLastRect = r;
                    }
                    if (!app.dockVisible) {
                        SDL_ShowWindow(app.dockWindow);
                        makeWindowClickThrough(app.dockWindow);
                        app.dockVisible = true;
                        std::cout << "dock: shown at " << r.x << "," << r.y
                                  << " " << r.w << "x" << r.h << std::endl;
                    }
                }
            } else if (app.dockVisible) {
                SDL_HideWindow(app.dockWindow);
                app.dockVisible = false;
                std::cout << "dock: hidden" << std::endl;
            }

            if (app.dockVisible && app.dockImGui) {
                SDL_GL_MakeCurrent(app.dockWindow, gl);
                ImGui::SetCurrentContext(app.dockImGui);
                ImGui_ImplOpenGL3_NewFrame();
                ImGui_ImplSDL2_NewFrame();
                ImGui::NewFrame();
                gBgAlpha = app.opacity;
                gTextBright = app.textBrightness;
                drawDockFrame(app, app.dockBold, elapsed);
                ImGui::Render();
                int ddw, ddh;
                SDL_GL_GetDrawableSize(app.dockWindow, &ddw, &ddh);
                glViewport(0, 0, ddw, ddh);
                glClearColor(0, 0, 0, 0);
                glClear(GL_COLOR_BUFFER_BIT);
                finishDrawData(ImGui::GetDrawData());
                ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
                SDL_GL_SwapWindow(app.dockWindow);
                SDL_GL_MakeCurrent(app.window, gl);
                ImGui::SetCurrentContext(app.mainImGui);
            }
        }

        if (!app.visible) continue;

        SDL_GL_MakeCurrent(app.window, gl);
        ImGui::SetCurrentContext(app.mainImGui);
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        gBgAlpha = app.opacity;
        gTextBright = app.textBrightness;
        applyTheme(1.0f);
        drawFrame(app, bold, elapsed);
        ImGui::Render();

        int dw, dh;
        SDL_GL_GetDrawableSize(app.window, &dw, &dh);
        glViewport(0, 0, dw, dh);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        finishDrawData(ImGui::GetDrawData());
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(app.window);
    }

    hotkeys.stop();
    toggleServer.stop();
    app.tracker.save();
    app.worker.reset();
    app.monitor.reset();
    if (app.dockImGui) {
        SDL_GL_MakeCurrent(app.dockWindow, gl);
        ImGui::SetCurrentContext(app.dockImGui);
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext(app.dockImGui);
        app.dockImGui = nullptr;
    }
    if (app.dockWindow) {
        SDL_DestroyWindow(app.dockWindow);
        app.dockWindow = nullptr;
    }
    SDL_GL_MakeCurrent(app.window, gl);
    ImGui::SetCurrentContext(app.mainImGui);
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext(app.mainImGui);
    SDL_GL_DeleteContext(gl);
    SDL_DestroyWindow(app.window);
    SDL_Quit();

    if (!demoRoot.empty()) {
        std::error_code ec;
        fs::remove_all(demoRoot, ec);
    }
    return 0;
}

}  // namespace hv
