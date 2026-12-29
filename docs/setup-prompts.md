# HermesVale Setup Prompts

Copy and paste any of the prompts below into your own Hermes Agent to wire it into **HermesVale** with minimal hand-editing. These same prompts are available inside the HUD behind the `?` button.

---

## 1. Enable Hermes local API (or Discord) for my profile

Paste this into your Hermes Agent (replace `<PROFILE_NAME>`, and if using Discord, `<HUD_BOT_ID>` and `<CHANNEL_ID>`):

```text
Wire yourself into my HermesVale WoW Forever HUD (profile <PROFILE_NAME>).
Option A (direct localhost API, fastest):
1. Ensure the Hermes gateway API server is enabled on 127.0.0.1:8642 (API_SERVER_ENABLED=true) and that my profile's .env has API_SERVER_KEY set.
2. Confirm GET http://127.0.0.1:8642/p/<PROFILE_NAME>/v1/models returns 200 with that key.
Option B (Discord fallback):
1. Allow messages from my HUD Discord bot (<HUD_BOT_ID>) in channel <CHANNEL_ID>.
2. When a message mentions you and starts with [HV#<tag>], answer the question using the attached WoW Forever context block.
3. Reply directly to that message (or include [HV#<tag>]) in 2-4 concise sentences for an in-game HUD.
```

---

## 2. Fill in my HermesVale `config.ini`

```text
Help me write my HermesVale config.ini. Ask me for my Hermes profile name, gateway port (default 8642), and optional Discord channel ID and bot user ID, then output a complete config.ini with a [bot.<profile>] section using kind = hermes_local (pointing api_key_file at my profile's .env with api_key_var = API_SERVER_KEY, never pasting raw keys) and an optional [bot.<profile>_discord] fallback.
```

---

## 3. Optional WoW Forever guide rules

Add to your Hermes Agent's `SOUL.md` or paste once in chat:

```text
When you answer a HermesVale WoW Forever question: keep it to 2-4 sentences so it fits cleanly on my overlay; use the character, zone, and quest context I send; only cite coordinates that are in the attached references or that you know for certain; never invent coordinates; and never claim to play the game for me.
```
