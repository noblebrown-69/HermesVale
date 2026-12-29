#pragma once
// Ready-to-paste setup prompts for wiring any Hermes Agent profile into HermesVale.
// Shown behind the HUD's "?" button and mirrored in docs/setup-prompts.md.

#include <cstddef>

namespace hv {

struct SetupPrompt {
    const char* title;
    const char* subtitle;
    const char* body;
};

inline constexpr SetupPrompt kSetupPrompts[] = {
    {
        "1. Enable Hermes local API (or Discord) for my profile",
        "Paste into your Hermes Agent to expose its local /p/<profile>/v1 endpoint or allow HV Discord tags.",
        "Wire yourself into my HermesVale WoW Forever HUD (profile <PROFILE_NAME>).\n"
        "Option A (direct localhost API, fastest):\n"
        "1. Ensure the Hermes gateway API server is enabled on 127.0.0.1:8642 (API_SERVER_ENABLED=true) and that my profile's .env has API_SERVER_KEY set.\n"
        "2. Confirm GET http://127.0.0.1:8642/p/<PROFILE_NAME>/v1/models returns 200 with that key.\n"
        "Option B (Discord fallback):\n"
        "1. Allow messages from my HUD Discord bot (<HUD_BOT_ID>) in channel <CHANNEL_ID>.\n"
        "2. When a message mentions you and starts with [HV#<tag>], answer the question using the attached WoW Forever context block.\n"
        "3. Reply directly to that message (or include [HV#<tag>]) in 2-4 concise sentences for an in-game HUD."
    },
    {
        "2. Fill in my HermesVale config.ini",
        "Paste into your Hermes Agent with your profile name and (optional) Discord IDs.",
        "Help me write my HermesVale config.ini. Ask me for my Hermes profile name, gateway port (default 8642), and optional Discord channel ID and bot user ID, then output a complete config.ini with a [bot.<profile>] section using kind = hermes_local (pointing api_key_file at my profile's .env with api_key_var = API_SERVER_KEY, never pasting raw keys) and an optional [bot.<profile>_discord] fallback."
    },
    {
        "3. Optional WoW Forever guide rules",
        "Paste into your Hermes Agent's SOUL.md or chat so answers stay crisp and honest.",
        "When you answer a HermesVale WoW Forever question: keep it to 2-4 sentences so it fits cleanly on my overlay; use the character, zone, and quest context I send; only cite coordinates that are in the attached references or that you know for certain; never invent coordinates; and never claim to play the game for me."
    },
};

inline constexpr std::size_t kSetupPromptCount = sizeof(kSetupPrompts) / sizeof(kSetupPrompts[0]);

}  // namespace hv
