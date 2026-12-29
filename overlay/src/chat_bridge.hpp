// Chat-log bridge: picks up questions typed in the in-game HermesVale panel.
//
// The addon cannot reach the network, so on Enter it whispers a tagged line to
// the player's own character ("[HV:<bot>] <question>"). With chat logging on,
// the client writes that line to Logs/WoWChatLog.txt. This tailer reads new
// lines, keeps only tagged lines sent by the player's own character, and hands
// the question to the bot router. Read-only: nothing is written to the game.

#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace hv {

struct GameQuestion {
    std::string bot;       // persona id from the tag, lowercased ("" = default)
    std::string question;
    std::string sender;    // sender as written in the log ("" when unknown)
    bool outgoing = false; // "To <name>:" whisper sent by the player
};

// Parses one chat-log line. Returns true if it carries a [HV:...] tag.
// ownName is the player's character (from the addon snapshot); when empty,
// only outgoing whispers are accepted, since only the player writes those.
bool parseChatLogQuestion(const std::string& line, const std::string& ownName, GameQuestion& out);

// Strips "|H...|h", "|cAARRGGBB", "|r" and similar escapes from chat text.
std::string stripChatEscapes(const std::string& s);

class ChatLogTail {
public:
    explicit ChatLogTail(std::filesystem::path file);

    // Reads complete lines appended since the last poll. Starts at the end of
    // an existing file so old questions are not replayed.
    std::vector<std::string> poll();

    const std::filesystem::path& file() const { return file_; }
    bool exists() const { return exists_; }

private:
    std::filesystem::path file_;
    std::uintmax_t offset_ = 0;
    std::string partial_;
    bool primed_ = false;
    bool exists_ = false;
};

}  // namespace hv
