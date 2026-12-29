# HermesVale

A lean, read-only **World of Warcraft: Forever** companion addon and desktop HUD wired directly to your local **Hermes Agent** (with Discord as an optional fallback). Sister project to [BlackGrok Mountain](https://github.com/noblebrown-69/BlackGrok-Mountain) — designed to sit cleanly alongside it in the same WoW client with zero collisions.

> **Status: v0.3.2.** The addon snapshot now records the character's race and sex, and the HUD adds the race to the context block (`Race: Tauren (male)`) and to the header (`(Warrior, Horde, Tauren)`), so the bot can address Horde characters by race. v0.3.1: Every question sent to a local Hermes bot now starts with a `[HermesVale in-game HUD ...]` header, so the bot knows it is answering the in-game overlay; set `player_name` (or a verbatim `header`) in `config.ini` to personalize it. v0.3.0: Questions leave the game through a pixel strip the HUD reads from the WoW window, because WoW Forever stopped writing the chat log. The chat-channel send path, the **Get answer** button, and `ReloadUI()` are gone. The opacity slider fades only backgrounds; a separate **Text** slider (60-100%, default 100, `text_brightness` in `config.ini`) sets text brightness, and text keeps a light dark shadow. Answers still appear in the docked click-through box over the in-game panel.

## Why HermesVale?

- **Direct localhost wiring (`kind = hermes_local`)**: Talks straight to your local Hermes Agent Gateway API (`http://127.0.0.1:8642/p/<profile>/v1/chat/completions`) with your agent's full `SOUL.md`, memory, skills, tools, and session continuity (`X-Hermes-Session-Id`) — no Discord round-trip or external API fees. Also supports `hermes chat -Q --oneshot` CLI mode if you don't run the gateway API.
- **Discord fallback (`kind = discord`)**: Posts tagged `[HV#<6hex>]` questions with your character, zone, quest log, and QuestData/Wowhead references to a configured Discord channel and watches for your Hermes bot's reply.
- **Clean coexistence with BlackGrok Mountain**: Distinct addon folder (`HermesVale`), SavedVariables (`HermesValeDB`), slash commands (`/hv`, `/hermesvale`), chat-log tag (`[HV:<bot>]`), Discord tag (`[HV#<6hex>]`), minimap ring position, default hotkey (`Ctrl+Shift+H`), and config directory (`~/.config/hermesvale` / `%APPDATA%\HermesVale`).
- **Strictly read-only**: Never automates gameplay, sends inputs, or reads WoW memory. Uses only SavedVariables, a private chat channel logged to `Logs/WoWChatLog.txt`, and `Answers.lua` loaded on `/reload`.

## Quick Start

### 1. Build the HUD

**Linux (Ubuntu/Debian/Fedora):**
```bash
cmake -S overlay -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
tools/run-bounded.sh -- ./build/hermesvale --self-test --config config.example.ini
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

Want a ready-made WoW Forever bot? [hermesvale-jaina](https://github.com/noblebrown-69/hermesvale-jaina) installs **Jaina**, a Hermes profile distribution with a WoW Forever knowledge base and update jobs, and writes this config section for you with one command.

Need help wiring your Hermes agent? Open [docs/setup-prompts.md](docs/setup-prompts.md) (or click `?` in the HUD) for ready-to-paste prompts.

### 3. Install the addon and launch

```bash
./build/hermesvale --install-addon
./build/hermesvale --watch-wow
```

In WoW, type `/reload`. Press **`Ctrl+Shift+H`** to show or hide the HUD. Click the teal **H** icon on the minimap ring (or run `/hv`) to open the in-game quest panel.

## Asking your Hermes Agent

Press **`Ctrl+Shift+H`**. The HUD expands if it was collapsed and puts the cursor in its input box. Type the question and press **Enter**. The HUD sends it directly to your configured local Hermes Agent (or through the configured Discord fallback), with your character, zone, coordinates, and quest log, and shows the answer. The HUD has to be running: start it with `hermesvale --watch-wow`, or see [scripts/autostart](scripts/autostart) for login auto-start.

### Docked live answers over the in-game panel (v0.2.0)

With docked mode on (the default), replies appear directly over the in-game `/hv` panel's results area in close to real time, so you don't need `/reload` to read them:

- Each outbound question carries the panel's resolution-independent results rectangle inside the `[HV:<bot>#<6hex>@x,y,w,h]` tag. Moving or resizing the panel updates the rectangle on the next send, without extra chat messages.
- The HUD finds the WoW client window (X11 / Wine on Linux, Win32 on Windows) and draws a borderless, always-on-top, click-through answer box styled like WoW chat over the panel's results area.
- The docked box hides whenever WoW loses focus, is minimized, or the `/hv` panel closes (`[HV:panel=close]`).
- Adjust alignment with `/hv dock nudge <x> <y>` (or `dock_offset_x` / `dock_offset_y` in `config.ini`), and toggle it with `/hv dock on|off` (or `dock_enabled = true|false`). The **Get answer** button stays available as a backup.

### Asking from inside the game (v0.2.0)

You can ask your Hermes bot from the in-game `/hv` panel without leaving WoW:

1. **Outbound (game to HUD):** Pressing Enter in the panel, or typing `/hv ask <question>`, joins a private per-character custom chat channel (`hv<8hex>`, passworded and hidden from your chat tabs), posts `[HV:<bot>#<6hex>] <question>`, and toggles `LoggingChat(false)` / `LoggingChat(true)` to flush `Logs/WoWChatLog.txt` to disk. The HUD reads your own character's lines, ignores `[BGM:...]` lines from BlackGrok Mountain, matches replies by tag, and forwards the question to the selected bot.
2. **Inbound (HUD to game):** When the bot replies, the HUD shows the answer on the overlay and atomically writes the latest answers to `Interface/AddOns/HermesVale/Answers.lua`. `--install-addon --force` keeps existing answers.
3. **Reload:** WoW only reads addon Lua files at login or `/reload`. While a question is pending, a **Get answer** button appears in the panel footer; clicking it calls `ReloadUI()` and reopens the panel with new answers marked `[NEW]`. For instant answers with no reload, use the docked box, or press `Ctrl+Shift+H` and ask on the HUD.

Drag the grip in the panel's bottom-right corner to resize it between 320x250 and 800x760. Its size and position are saved per account, and the result rows reflow to fit.

## In-Game Commands

| Command | Action |
| --- | --- |
| `/hv` or `/hermesvale` | Open or close the see-through in-game panel |
| `/hv bot [name]` | Show or switch the active bot (right-clicking the minimap icon also cycles bots) |
| `/hv opacity [10-100]` | Adjust panel opacity (default 30%) |
| `/hv minimap` | Restore the minimap button on the ring edge |
| `/hv find <text>` | Search bundled quests |
| `/hv ask <question>` | Send a question to the selected bot from inside the game |
| `/hv dock on\|off` | Turn the docked click-through answer box on or off |
| `/hv dock nudge <x> <y>` | Nudge the docked answer box by pixels |
| `/hv status` | Print current character snapshot status |

## CLI Flags

- `--ask "<question>" [--bot <id>]`: Ask one question from the terminal and print the reply.
- `--watch-wow`: Run quietly until WoW starts, then show the HUD.
- `--toggle`: Toggle a running HUD instance (useful for desktop shortcuts).
- `--install-addon [--force]`: Install `addon/HermesVale` into your WoW Forever `Interface/AddOns` folder and sync `BotList.lua` from `config.ini`.
- `--self-test [--config <path>]`: Run offline unit tests (zero network).

## Testing

On Linux, run every ad-hoc GUI or AppImage QA launch on an **isolated display**
(never your active desktop) through the bounded launcher:

```bash
tools/run-bounded.sh --timeout 120 -- <binary> --config <test-config>
```

Use a separate test config based on `config.example.ini`, with a unique filename
such as `/tmp/hermesvale-qa.ini`. The launcher stops the whole process group when the
command exits, the timeout expires, or the launcher is interrupted, including
child processes of AppImage runtimes. Run it in the foreground and do not nest
calls. Use the normal launch command for your everyday HUD.

To check for leftovers before and after a test, pass only that unique test
config path to `--pattern`:

```bash
tools/run-bounded.sh --timeout 120 --pattern '/tmp/hermesvale-qa[.]ini' -- ./build/hermesvale --config /tmp/hermesvale-qa.ini
```

Do not use a broad `--pattern hermesvale` on a machine running the live HUD,
because it also matches the live HUD.

## License

MIT — see [LICENSE](LICENSE).
