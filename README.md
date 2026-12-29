# HermesVale

A lean, read-only **World of Warcraft: Forever** companion addon and desktop HUD wired directly to your local **Hermes Agent** (with Discord as an optional fallback). Sister project to [BlackGrok Mountain](https://github.com/noblebrown-69/BlackGrok-Mountain) — designed to sit cleanly alongside it in the same WoW client with zero collisions.

> **Status: v0.5.2.** Each quest in the context now carries its id (`- Lost in Battle [#4921]`). The automatic Wowhead Classic lookup is gone (`auto_wowhead` and `--wowhead` are retired) and `/quest` and `/wowhead` give Wowhead Forever links. The addon sends the character level at login and on level-up, so the HUD, context and journal stay current. `--live "S|Name|20|0|0|" --context` previews live state. v0.5.1: Reviewer replies: each of `CORRECTION` and `NOTE-FOR-BOT` ends at the end of its line, so a reviewer's own comment is never shown as the correction or passed on to the bot. v0.5.0: An optional [live reviewer](#live-reviewer-optional) can check each answer over Discord and send corrections back to the HUD. v0.4.1: Fixes from the first live session: group kills are counted separately, debriefs stick to observed facts and are checked, quest objectives reach the HUD without a reload, and every question to a local Hermes bot carries faction voice rules. v0.4.0: Automatic combat logging now feeds a session summary, live quest progress, a per-character journal, and a once-per-session debrief that lets your Hermes bot remember what happened (see [Combat Intelligence](#combat-intelligence-v040)). The HUD also has the same app icon as BlackGrok Mountain. v0.3.2: The addon snapshot now records the character's race and sex, and the HUD adds the race to the context block (`Race: Tauren (male)`) and to the header (`(Warrior, Horde, Tauren)`), so the bot can address Horde characters by race. v0.3.1: Every question sent to a local Hermes bot now starts with a `[HermesVale in-game HUD ...]` header, so the bot knows it is answering the in-game overlay; set `player_name` (or a verbatim `header`) in `config.ini` to personalize it. v0.3.0: Questions leave the game through a pixel strip the HUD reads from the WoW window, because WoW Forever stopped writing the chat log. The chat-channel send path, the **Get answer** button, and `ReloadUI()` are gone. The opacity slider fades only backgrounds; a separate **Text** slider (60-100%, default 100, `text_brightness` in `config.ini`) sets text brightness, and text keeps a light dark shadow. Answers still appear in the docked click-through box over the in-game panel.

## Why HermesVale?

- **Direct localhost wiring (`kind = hermes_local`)**: Talks straight to your local Hermes Agent Gateway API (`http://127.0.0.1:8642/p/<profile>/v1/chat/completions`) with your agent's full `SOUL.md`, memory, skills, tools, and session continuity (`X-Hermes-Session-Id`) — no Discord round-trip or external API fees. Also supports `hermes chat -Q --oneshot` CLI mode if you don't run the gateway API.
- **Discord fallback (`kind = discord`)**: Posts tagged `[HV#<6hex>]` questions with your character, zone, quest log, and QuestData references to a configured Discord channel and watches for your Hermes bot's reply.
- **Clean coexistence with BlackGrok Mountain**: Distinct addon folder (`HermesVale`), SavedVariables (`HermesValeDB`), slash commands (`/hv`, `/hermesvale`), pixel-strip bot index, Discord tag (`[HV#<6hex>]`), minimap ring position, default hotkey (`Ctrl+Shift+H`), and config directory (`~/.config/hermesvale` / `%APPDATA%\HermesVale`).
- **Strictly read-only**: Never automates gameplay, sends inputs, or reads WoW memory. The addon only turns on the game's combat log (optional), writes its own SavedVariables and paints a pixel strip on screen; the HUD only reads that strip and the SavedVariables. No input is sent to the game.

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

- Each outbound question carries the panel's resolution-independent results rectangle in the pixel-strip frame. Opening, moving, or resizing the panel paints the rectangle again, so the box stays aligned.
- The HUD finds the WoW client window (X11 / Wine on Linux, Win32 on Windows) and draws a borderless, always-on-top, click-through answer box styled like WoW chat over the panel's results area.
- The docked box hides whenever WoW loses focus, is minimized, or the `/hv` panel closes (a panel-close frame on the strip).
- Adjust alignment with `/hv dock nudge <x> <y>` (or `dock_offset_x` / `dock_offset_y` in `config.ini`), and toggle it with `/hv dock on|off` (or `dock_enabled = true|false`).

### Asking from inside the game (pixel bridge, v0.3.0)

You can ask your Hermes bot from the in-game `/hv` panel without leaving WoW. Nothing goes through chat, and nothing needs a `/reload`:

1. **Outbound (game to HUD):** Pressing Enter in the panel, or typing `/hv ask <question>`, makes the addon paint a thin strip of solid colour cells along the top edge of the screen. Each cell is one of eight colours and carries 3 bits. The question, the selected bot, a sequence number, a checksum, and the panel's results rectangle are encoded into those cells, a page at a time, and the pages repeat once so a missed poll still lands. Panel open/close and `/hv dock` commands use the same strip.
2. **Reading (HUD):** The HUD finds the WoW client window and passively reads that band of pixels from the screen, then decodes and checks the frame. It only reads pixels: it never sends input to the game, never types, and never reloads the UI.
3. **Answer:** The HUD sends the question, with your character, race, faction, zone and quests, to the selected bot, and draws the reply in the docked click-through box over the panel's results area (and in the HUD itself).

Drag the grip in the panel's bottom-right corner to resize it between 320x250 and 800x760. Its size and position are saved per account, and the result rows reflow to fit.

## Quest data

Since v0.5.2, each quest in the context sent with a question carries its id, for example `- Lost in Battle [#4921]`. The addon records the `questID` of every quest in the log, and the HUD adds it after the quest title. A Hermes profile such as [hermesvale-jaina](https://github.com/noblebrown-69/hermesvale-jaina) looks the id up in its local Questie Forever index, by id first and then by name, and that profile's quest updater keeps the index current after game patches. The HUD itself does no quest lookups.

The automatic Wowhead Classic lookup was removed in v0.5.2, because Classic pages can describe different quests and ids than WoW Forever. The manual `/quest` and `/wowhead` commands give Wowhead Forever links.

See [docs/QUEST-DATA.md](docs/QUEST-DATA.md) for the full pipeline.

## Combat Intelligence (v0.4.0)

HermesVale learns from your sessions in two ways: a factual journal, and lessons your Hermes bot saves to its own memory.

- **Automatic combat logging.** On login the addon turns on combat logging (and advanced combat logging, which adds health and level). `/hv log` toggles it and the choice is saved. If the client refuses, the addon asks you to type `/combatlog`.
- **Session summary.** Every question carries at most 600 characters: last fight, biggest hits taken, deaths, close calls (under 25% health), kills, group kills, and XP per hour. A kill is yours when you or your pet landed the killing blow or damaged the mob; kills by the rest of your group are counted separately. The same summary is in the HUD's details panel.
- **Quest progress.** Objectives appear in the HUD and in the bot's context, such as `6/15 Defias Trapper`. Kill objectives advance from the combat log, and the addon sends objectives, counts and XP when you open the panel or ask, so no `/reload` is needed. A turn-in hint is shown only when the game or the bundled quest data provides one.
- **Journal.** One Markdown file per character, at most 8 KB: deaths and close calls, XP per hour by zone, deaths per session (times in UTC), and time and damage per fight for each mob, taken from solo fights. `hermesvale --replay` rebuilds a journal from the whole newest combat log. It is written every five minutes and when a session ends. By default it goes to `~/.hermes/profiles/<profile>/knowledge/live/` when that profile has a `knowledge/` folder, otherwise to `~/.local/share/hermesvale/journal/` (Linux) or `%LOCALAPPDATA%\HermesVale\journal\` (Windows). Other players' names are not recorded.
- **Debrief.** Once per session, when WoW exits (with `--watch-wow`), after 20 minutes without combat, or on `/hv debrief`, HermesVale sends your local Hermes bot the session's facts and asks it to save one or two plain observations with its memory tool. If the reply claims a death in a session without one, or names a mob the facts left out, HermesVale logs a warning and sends one correction. A closing PvP line is stripped from the reply. Automatic debriefs need at least five fights or one death. Hermes loads memory into its prompt when a session starts, so a continuing session sees a new lesson through the debrief exchange in its history until the prompt is rebuilt. Your bot's SOUL must allow the memory tool for a `[HermesVale session debrief]`.
- **Voice rules.** Every question to a local Hermes bot carries short rules for the character's faction. The default is neutral. Point `voice_rules` (global or per bot) at a text file with `[all]`, `[alliance]` and `[horde]` sections, where `{race}`, `{class}` and `{faction}` are filled in, or set it to `off`.
- **Tips.** With Watch off, only a short note on what killed you appears. Watch mode adds a warning when you pull a mob that has killed you at least twice, plus the existing alerts.

```ini
# journal_dir = ~/wow-journal   # or "off"
death_tips = true
debrief = true                  # false keeps only /hv debrief
debrief_idle_minutes = 20       # 2-240
```

## Live reviewer (optional)

A second bot, or a person, can review your companion's answers as they happen. This is off by default. When it is on, **every question, answer and (unless disabled) context block is posted to the Discord channel you choose**, so use a private channel.

```ini
[monitor]
enabled = true
# Token of the Discord bot the HUD posts as
discord_token_file = /path/to/discord-bot-token
channel_id = 000000000000000000
# The bot (or person) that reviews answers
reviewer_user_id = 000000000000000000
reviewer_name = Reviewer
include_context = true
inject_notes = true
```

The posting bot needs permission to view the channel, send messages and read message history. Enable its Message Content intent if your reviewer replies without mentioning it. If the reviewer is a bot, it must accept mentions from other bots.

After each answer, debrief or debrief retry, HermesVale posts in the background:

```text
<@REVIEWER_ID> [HV#a1b2c3] My Bot · answer · Aldric (Human Warrior, Alliance, L19, Westfall) · 2.3s · tools: memory
**Q:** Where should I go next?
**A:** Head east.
```

The kind is `answer`, `debrief` or `retry`. The tool list comes from the Hermes gateway's session history when the bot has a `session_id`; otherwise it reads `unknown`. Long exchanges continue in `[HV#a1b2c3 cont]` messages, and with `include_context` the context follows as one `[HV#a1b2c3 ctx]` message. Only the reviewer is pinged, and only by the first message. With `--watch-wow`, a quiet `My Bot session started` or `My Bot session ended` line marks WoW starting and stopping.

The reviewer has 10 minutes to reply to that message or include its `[HV#a1b2c3]` tag:

```text
VERDICT: WRONG
CORRECTION: The camp is west of here.
NOTE-FOR-BOT: Check the zone map before giving directions.
```

- `VERDICT` is required: `OK` adds a small check beside the answer in the HUD, `MINOR` an amber badge and `WRONG` a red one.
- `CORRECTION` (optional) appears under the answer, labeled with `reviewer_name`, and in the docked box if that answer is still the latest one there.
- `NOTE-FOR-BOT` (optional; `NOTE-FOR-JAINA` also works) is added once to the context of that bot's next question when `inject_notes` is on. Only that line's text is passed on; other lines in the reply, such as an in-character comment, are ignored. Each field ends at the end of its line. Up to three notes of 300 characters wait in the queue.

Replies from anyone else are ignored. Posts, reviews and failures are written to the HUD's output with a `monitor:` prefix. `--ask` from the terminal is not mirrored.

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
| `/hv log [on\|off]` | Toggle automatic combat logging |
| `/hv debrief` | Have your Hermes bot review this session and remember its lessons |
| `/hv status` | Print current character snapshot status |

## CLI Flags

- `--ask "<question>" [--bot <id>]`: Ask one question from the terminal and print the reply.
- `--ask /debrief`: Run the session debrief from the terminal.
- `--context`: Print the context block a question would carry.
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
