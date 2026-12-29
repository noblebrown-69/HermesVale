# HermesVale

A lean, read-only **World of Warcraft: Forever** companion addon and desktop HUD wired directly to your local **Hermes Agent** (with Discord as an optional fallback). Sister project to [BlackGrok Mountain](https://github.com/noblebrown-69/BlackGrok-Mountain) — designed to sit cleanly alongside it in the same WoW client with zero collisions.

## Why HermesVale?

- **Direct localhost wiring (`kind = hermes_local`)**: Talks straight to your local Hermes Agent Gateway API (`http://127.0.0.1:8642/p/<profile>/v1/chat/completions`) with your agent's full `SOUL.md`, memory, skills, tools, and session continuity (`X-Hermes-Session-Id`) — no Discord round-trip or external API fees. Also supports `hermes chat -Q --oneshot` CLI mode if you don't run the gateway API.
- **Discord fallback (`kind = discord`)**: Posts tagged `[HV#<6hex>]` questions with your character, zone, quest log, and QuestData/Wowhead references to a configured Discord channel and watches for your Hermes bot's reply.
- **Clean coexistence with BlackGrok Mountain**: Distinct addon folder (`HermesVale`), SavedVariables (`HermesValeDB`), slash commands (`/hv`, `/hermesvale`), chat-log tag (`[HV:<bot>]`), Discord tag (`[HV#<6hex>]`), minimap ring position, default hotkey (`Ctrl+Shift+H`), and config directory (`~/.config/hermesvale` / `%APPDATA%\HermesVale`).
- **Strictly read-only**: Never automates gameplay, sends inputs, or reads WoW memory. Uses only SavedVariables and `Logs/WoWChatLog.txt`.

## Quick Start

### 1. Build the HUD

**Linux (Ubuntu/Debian/Fedora):**
```bash
cmake -S overlay -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/hermesvale --self-test --config config.example.ini
```

**Windows (MSVC):**
```powershell
cmake -S overlay -B build -DHV_FETCH_SDL2=ON
cmake --build build --config Release --parallel
.\build\Release\hermesvale.exe --self-test --config config.example.ini
```

### 2. Configure your Hermes profile

Copy `config.example.ini` to `~/.config/hermesvale/config.ini` (Linux) or `%APPDATA%\HermesVale\config.ini` (Windows), and point `[bot.<name>]` at your local Hermes gateway and profile:

```ini
default_bot = my_hermes

[bot.my_hermes]
name = My Hermes
kind = hermes_local
endpoint = http://127.0.0.1:8642
profile = my_profile
api_key_file = /home/you/.hermes/profiles/my_profile/.env
api_key_var = API_SERVER_KEY
session_id = hermesvale-my_profile
timeout = 90
```

Need help wiring your Hermes agent? Open [docs/setup-prompts.md](docs/setup-prompts.md) (or click `?` in the HUD) for ready-to-paste prompts.

### 3. Install the addon and launch

```bash
./build/hermesvale --install-addon
./build/hermesvale --watch-wow
```

In WoW, type `/reload`. Press **`Ctrl+Shift+H`** to show or hide the HUD. Click the teal **H** icon on the minimap ring (or run `/hv`) to open the in-game quest panel.

## Asking your Hermes Agent (v0.1.1)

Press **Ctrl+Shift+H**. The HUD expands if it was collapsed and puts the cursor in its input box. Type the question and press **Enter**. The HUD sends it directly to your configured local Hermes Agent (or through the configured Discord fallback), with your character, zone, coordinates, and quest log, and shows the answer. The HUD has to be running: start it with `hermesvale --watch-wow`, or see [scripts/autostart](scripts/autostart) for login auto-start.

The in-game panel searches bundled quests. Type a quest, NPC, or place, for example Mankrik, to see locations from the addon's own data.

HermesVale v0.1.0 whispered a tagged question to your own character so the HUD could read it from the chat log. On WoW Forever the server rejects that whisper ("No player named ... is currently playing."), and the client writes the chat log to disk in bursts several minutes apart. Since v0.1.1 the panel sends no chat. Pressing Enter there, or typing `/hv ask`, shows how to ask on the HUD. The HUD still reads tagged lines from the chat log if any arrive, for example from a custom channel.

Drag the grip in the panel's bottom-right corner to resize it between 320x250 and 800x760. Its size and position are saved per account, and the result rows reflow to fit.

## In-Game Commands

| Command | Action |
| --- | --- |
| `/hv` or `/hermesvale` | Open or close the see-through in-game panel |
| `/hv bot [name]` | Show or switch the active bot (right-clicking the minimap icon also cycles bots) |
| `/hv opacity [10-100]` | Adjust panel opacity (default 30%) |
| `/hv minimap` | Restore the minimap button on the ring edge |
| `/hv find <text>` | Search bundled quests |
| `/hv ask [question]` | Show how to ask the selected bot on the HUD |
| `/hv status` | Print current character snapshot status |

## CLI Flags

- `--ask "<question>" [--bot <id>]`: Ask one question from the terminal and print the reply.
- `--watch-wow`: Run quietly until WoW starts, then show the HUD.
- `--toggle`: Toggle a running HUD instance (useful for desktop shortcuts).
- `--install-addon [--force]`: Install `addon/HermesVale` into your WoW Forever `Interface/AddOns` folder and sync `BotList.lua` from `config.ini`.
- `--self-test [--config <path>]`: Run offline unit tests (zero network).

## License

MIT — see [LICENSE](LICENSE).
