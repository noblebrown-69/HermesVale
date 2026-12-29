# HermesVale: v1 Architecture

Target game: **World of Warcraft: Forever 1.60.1** (addon `## Interface: 16001`).
Target platforms: Linux (single AppImage) and Windows (single portable `.exe`).

## 1. Portable C++20 overlay

One codebase, one binary per platform.

- **UI toolkit:** SDL3 for the window, events, and rendering; Dear ImGui for the
  HUD. Both are vendored or fetched at configure time so the result stays a
  single self-contained executable.
- **Window:** borderless, always-on-top, semi-transparent, draggable by its
  title strip. Position, size, and opacity persist in a local config file.
- **Interaction:** a global hotkey opens the question box; optional
  push-to-talk later. A bot picker sits at the top of the window.
- **Shared core** (no OS calls): HUD layout, combat-log tailer,
  `SavedVariables` reader, config, bot router, lookup clients.

### Minimal OS shims

Everything platform-specific lives behind a small interface
(`platform.hpp`: window hints, global hotkey, window capture, WoW folder
discovery):

| Concern | `platform_linux` | `platform_win32` |
| --- | --- | --- |
| Transparent always-on-top window | X11 (`_NET_WM_STATE_ABOVE`, ARGB visual); Wayland via SDL3's Wayland backend | Win32 layered window (`WS_EX_LAYERED`, `WS_EX_TOPMOST`) |
| Global hotkey | X11 `XGrabKey`; Wayland via the desktop portal GlobalShortcuts | `RegisterHotKey` |
| Window capture | PipeWire + xdg-desktop-portal on Wayland; X11 `XGetImage`/XComposite on X11 | DXGI Desktop Duplication |
| WoW folder | Wine prefix / Proton compatdata `_forever_` folder, or `HV_WOW_ROOT` | `<WoW>\_forever_`, or `HV_WOW_ROOT` |

The starter in `overlay/src/main.cpp` already implements WoW folder and
combat-log discovery with no external dependencies, so it builds today on both
platforms.

## 2. Read-only live context pipeline

Three read-only sources, merged into one context snapshot for the bot:

1. **Combat log tail.** When combat logging is on, the game appends to
   `Logs/WoWCombatLog-*.txt` (or `WoWCombatLog.txt`) continuously. The overlay
   watches the newest file and tails new lines into the combat tracker (section 2b).
2. **Addon snapshot.** `WTF/Account/<account>/SavedVariables/HermesVale.lua`
   holds character, zone, quests, bags, and gear. The game writes it on
   `/reload` and logout, so the overlay treats it as the latest known state and
   re-reads it when the file changes.
3. **On-demand window capture.** A single frame of the game window, taken when
   the user asks a question (or at a low cadence if enabled), lets the bot read
   what is on screen: quest text, tooltips, the map.

No source reads game memory, injects code, or sends input.

## 2a. Questions from the game: the pixel bridge

WoW Forever stopped writing `Logs/WoWChatLog.txt`, so questions no longer travel through a chat channel or the chat log, and answers are no longer delivered through `Answers.lua` and a `/reload`.

1. **Addon paints.** When the player presses Enter in the in-game `/hv` panel, or types `/hv ask <question>`, the addon draws a strip of solid colour cells along the top edge of the screen. Each cell is one of eight colours (3 bits). The frame carries a calibration preamble, the message type, a sequence number, the bot index, page numbers, the payload, and a CRC-16. A question payload holds the panel's results rectangle and the question text. Panel open/close, dock on/off, and dock nudge are frames on the same strip. Long questions are split into pages, and each page run is repeated once.
2. **HUD reads.** The HUD finds the WoW window and passively captures the top band of the screen, decodes the cells, and verifies the checksum. It only reads pixels: no input injection, no typing, no reload, and no chat.
3. **Answer overlay.** The HUD sends the question with the context snapshot to the selected bot and draws the reply in a borderless, always-on-top, click-through box docked over the in-game panel's results area, and in the HUD itself.

The addon snapshot also records the character's race and sex, which the HUD adds to the context and to the `[HermesVale in-game HUD ...]` header sent to local Hermes bots.

## 2b. Combat intelligence (v0.4.0)

```
WoWCombatLog ──┐                                  ┌─> summary (<=600 chars) ──> HUD panel, question context
SavedVariables ┼─> CombatTracker ─────────────────┼─> quest progress ─────────> HUD panel, question context
live state (7) ┘   (overlay/src/combat_insight)   ├─> insights ───────────────> GameWatcher (30 s per kind)
                                                  ├─> character-<name>.md ────> bot's knowledge search
                                                  └─> debrief (<=2600 chars) ─> Hermes memory tool ─> MEMORY.md
```

- **Decoding.** `decodeCombatEvent` locates the advanced block by its GUID and float coordinates, so one path reads the classic layout and the WoW Forever v22 layout. The player is the unit flagged AFFILIATION_MINE. `SWING_DAMAGE_LANDED` contributes health only, so swings are not counted twice.
- **Kills.** A death is credited when the player or their pet landed the killing blow or damaged the mob. Other `PARTY_KILL`s by group members are group kills: a separate count that advances quests but adds no mob rows. Fights shared with a group are left out of per-fight averages.
- **Sessions.** Fights end after a 12 s gap in log time. On startup the tracker replays up to four hours if WoW is running. A session ends when WoW exits under `--watch-wow` or after `debrief_idle_minutes`.
- **Quests.** Addon counts are authoritative; logged kills only fill the time since them. Objectives are matched on the exact mob name. Because SavedVariables flush only on reload or logout, the addon sends one page (type 7) of XP and changed counts before a question and after opening the panel. The first time a quest is sent in a session its objective text goes along, in up to three pages, and the tracker creates objectives the snapshot lacks. The combat log has no XP, so the addon keeps a cumulative per-zone ledger and the tracker journals its growth.
- **Journal.** The Markdown is itself the stored state, one self-describing fact per line so line-based search works. A bookmark prevents double counting on replay. Writes go through a temporary file and a rename.
- **Debrief.** For `hermes_local` bots only, at most once per session, with lookups skipped. The journal records how far it has debriefed, so a restart does not repeat it. `BotWorker` checks the reply against the facts captured when the debrief was built and sends at most one correction. The persona and voice rules are omitted for debriefs.

## 2c. Quest data pipeline

Since v0.5.2 the addon records each quest's `questID`, in the SavedVariables snapshot and in the live `Q|<questID>|...` pixel pages, and the HUD writes it after the quest title in the context block (`- Lost in Battle [#4921]`). The Hermes profile looks the quest up in its own local Questie Forever index, by id first and then by name; the HUD performs no quest lookup. The profile's quest updater keeps that index current when the game client or QuestieDB changes. The updater lives in the Hermes bot template ([hermesvale-jaina](https://github.com/noblebrown-69/hermesvale-jaina)), because the profile owns the index and the HUD should not run Python. The automatic Wowhead Classic lookup was removed in v0.5.2, since Classic pages can differ from WoW Forever. Details: [QUEST-DATA.md](QUEST-DATA.md).

## 3. Companion Lua addon

`addon/HermesVale/`, `## Interface: 16001`.

- Snapshots character (name, realm, class, level, faction), zone (name,
  subzone, map), quest log, bag summary, and equipped gear into
  `HermesValeDB`.
- Triggers: login, entering the world, zone change, quest log updates, and
  logout. Debounced so frequent events do not churn.
- Slash commands: `/hv` (status), `/hv snapshot` (force a snapshot),
  `/hv help`.
- Uses modern namespaced APIs (`C_Map`, `C_QuestLog`, `C_Container`) with
  nil-safe guards and falls back to legacy globals where needed.
- **Zero protected calls.** No targeting, no casting, no secure frame changes,
  no network, no file I/O beyond its own `SavedVariables`.

## 4. Bot router

- **Session bot picker.** The user chooses which bot handles the session.
  - Grok Bot assistants, reached over Discord or through a webhook routine.
  - Optional direct xAI API personas.
- **Request shape.** Each question carries the user's text plus the current
  context snapshot (character, zone, quests, recent combat events, optional
  screenshot).
- **External lookups** the bot side may use:
  - Quest details from the profile's own local quest index, matched by the `[#id]` the HUD sends (see section 2c).
  - Warcraft Logs and Armory character data.
  - WoW Forever shared-market Auction House data from player-scanned trackers,
    plus the user's own Auctionator/AHDB scans.
- **Endpoint keys.** Any keys live only in the user's local config or
  environment, never in the repository.

## 4a. Live reviewer (optional)

`monitor.cpp` adds an opt-in review loop over Discord, configured in `[monitor]` and reusing the token loading, tags, JSON parsing and retry parsing of `discord_client.cpp`. No thread exists unless it is enabled.

- **Capture.** `BotWorker` hands each successful exchange (answer, debrief, debrief retry) to `Monitor` with its context and timing. Slash commands, demo answers and failed requests are skipped, as are answers from a Discord bot that is itself the reviewer.
- **Delivery.** One worker thread owns a FIFO queue. Before posting it reads the turn's tool calls, read-only, from the gateway's `GET /api/sessions/<id>/messages`, which serves the profile's `state.db` and follows compacted sessions. Messages are split at 2000 bytes on line or word boundaries. `allowed_mentions` admits only the reviewer. HTTP 429 responses wait out `retry_after`; network and 5xx errors back off exponentially for up to eight retries; any post that is finally dropped is logged. A nonce keeps retries from duplicating a message.
- **Replies.** The thread polls `GET /channels/<id>/messages?after=<cursor>` every 3 s only while a tag is pending, for at most 10 minutes per tag, and otherwise blocks on a condition variable. A reply must come from `reviewer_user_id` and either reference one of the exchange's messages or contain its tag. The first reply with a valid `VERDICT` closes the tag.
- **Feedback.** The UI thread collects reviews beside bot replies and attaches the verdict and correction to the chat entry; a review of a debrief reply the HUD has replaced is only logged, though its note still counts. Each field is read from its own line only, so the reviewer's free-form comment never reaches the HUD's correction or the bot. Notes wait per bot (newest 3, 300 characters each) and are prepended once to the context of that bot's next question, not to debriefs. The HUD's `session ended` notice waits for an in-flight debrief.

## 5. v1 milestones

| # | Milestone | Owner suggestion | Done when |
| --- | --- | --- | --- |
| M0 | Starter scaffold: build, `--version`, `--self-test`, addon skeleton | either | Builds and runs on Linux and Windows |
| M1 | Transparent, draggable, always-on-top window with SDL3 + ImGui | shared | Window shows on both platforms, opacity adjustable |
| M2a | Linux shim: X11/Wayland window, hotkey, PipeWire/X11 capture | Linux collaborator | Hotkey opens the question box; capture returns a frame |
| M2b | Windows shim: layered window, `RegisterHotKey`, DXGI capture | Windows collaborator | Same checks on Windows |
| M3 | Combat-log tailer and `SavedVariables` reader | shared | Context snapshot updates live while playing |
| M4 | Addon: bags, gear, talents; `/hv log` to toggle combat logging | either | Snapshot contains bags and gear after `/reload` |
| M5 | Bot router: local OpenAI-compatible endpoint first, then Grok Bot webhook | shared | A typed question returns an answer in the HUD |
| M6 | Lookups: Armory/Warcraft Logs, Auction House data | shared | Answers cite looked-up data |
| M7 | Packaging: Linux AppImage, portable Windows `.exe` | split by platform | Single file runs on a clean machine of each OS |

## Safety boundary (applies to every milestone)

A read-only overlay, designed to stay within the rules. Anti-cheat cleanliness
and Blizzard policy approval are separate claims:

1. **Lua companion addon.** Uses only Blizzard's sanctioned UI API: zero
   protected calls, no networking, no targeting, and no file I/O beyond its own
   `SavedVariables`.
2. **Overlay window and file readers (anti-cheat clean).** A standard borderless
   always-on-top desktop window, the same class as Discord or OBS, reading only
   files WoW itself writes (`Logs/WoWCombatLog-*.txt` and `SavedVariables`).
   Zero memory reading, zero DLL or process injection, zero input synthesis,
   zero automated targeting.
3. **AI advisor and Blizzard policy.** Anti-cheat cleanliness is not Blizzard
   policy approval. Blizzard does not pre-approve third-party tools,
   enforcement is opaque, and use is at the player's own risk. Proactive Watch
   is opt-in and off by default, so the default experience is purely
   user-initiated Q&A.

The overlay may suggest; the player acts. The game must run in Windowed
(Fullscreen) / borderless fullscreen, not exclusive fullscreen, or the OS keeps
the overlay behind the game window.
