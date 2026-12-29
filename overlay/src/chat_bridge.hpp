#pragma once
// Tails WoW's Logs/WoWChatLog.txt for tagged questions and dock control markers
// sent by the in-game addon over the player's private per-character channel
// (or a self-whisper).
//
// Question wire formats:
//   [HV:<bot>#<6hex>@<x>,<y>,<w>,<h>] <question>
//   [HV:<bot>#<6hex>] <question>
//   [HV:<bot>] <question>
//   [HV] <question>
//
// Dock control wire formats:
//   [HV:panel=open@<x>,<y>,<w>,<h>]
//   [HV:panel=open]
//   [HV:panel=close]
//   [HV:dock=on] / [HV:dock=on@<x>,<y>,<w>,<h>]
//   [HV:dock=off]
//   [HV:nudge=<dx>,<dy>]
//
// Read-only: tails a plain log file; never touches WoW memory or sends input.

#include "dock.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace hv {

struct GameQuestion {
    std::string bot;       // optional bot id or name after [HV:...]
    std::string tag;       // optional 6-hex correlation tag after #
    std::string question;  // trimmed question text
    std::string sender;    // character name parsed from the log header
    std::string channel;   // channel name if sent over a custom channel
    bool outgoing = false; // true for "To [Name]:" whisper lines
    NormalizedRect dockRect;  // optional normalized results-area rect from @x,y,w,h
};

enum class GameControlKind {
    None,
    PanelOpen,
    PanelClose,
    DockOn,
    DockOff,
    Nudge,
};

struct GameControl {
    GameControlKind kind = GameControlKind::None;
    NormalizedRect dockRect;  // valid on PanelOpen / DockOn when @x,y,w,h is present
    int nudgeX = 0;
    int nudgeY = 0;
    std::string sender;
    std::string channel;
};

// Strips WoW chat hyperlink and colour escapes (|H...|h...|h, |cXXXXXXXX, |r).
std::string stripChatEscapes(const std::string& s);

// Parses one WoWChatLog.txt line. Returns true only when it carries a [HV...]
// question tag with non-empty question text and belongs to ownName.
bool parseChatLogQuestion(const std::string& rawLine, const std::string& ownName, GameQuestion& out);

// Parses one WoWChatLog.txt line for a [HV:panel=...|dock=...|nudge=...] control
// marker belonging to ownName.
bool parseChatLogControl(const std::string& rawLine, const std::string& ownName, GameControl& out);

// Tails a single chat log file from EOF on first poll so old history is never
// replayed on HUD startup. Recovers if the file is truncated or recreated.
class ChatLogTail {
public:
    ChatLogTail() = default;
    explicit ChatLogTail(std::filesystem::path file);

    std::vector<std::string> poll();
    const std::filesystem::path& file() const { return file_; }
    bool exists() const { return exists_; }

private:
    std::filesystem::path file_;
    std::uintmax_t offset_ = 0;
    bool primed_ = false;
    bool exists_ = false;
    std::string partial_;
};

}  // namespace hv

