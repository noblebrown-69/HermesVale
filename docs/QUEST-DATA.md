# HermesVale: quest data

How a quest in the player's log reaches the Hermes bot as a quest id, how the bot turns that id into quest details, and how those details stay current after game patches.

## Contents

- [The pipeline](#the-pipeline)
- [1. The addon records the quest id](#1-the-addon-records-the-quest-id)
- [2. The HUD writes the id into the context](#2-the-hud-writes-the-id-into-the-context)
- [3. The Hermes profile looks the quest up](#3-the-hermes-profile-looks-the-quest-up)
- [4. The updater keeps the index current](#4-the-updater-keeps-the-index-current)
- [Why the Classic Wowhead lookup was removed](#why-the-classic-wowhead-lookup-was-removed)
- [Where the updater lives, and why](#where-the-updater-lives-and-why)

## The pipeline

```mermaid
flowchart LR
    A["Addon: quest log with questID"] --> B["SavedVariables and live pixel pages"]
    B --> C["HUD context: - Lost in Battle [#4921]"]
    C --> D["Hermes profile: lookup by id, then name"]
    D --> E["Local Questie Forever index: quest card with Wowhead Forever link"]
    F["Quest updater: game patch or new QuestieDB"] --> E
```

| Step | Where | What happens |
| --- | --- | --- |
| 1 | `addon/HermesVale/HermesVale.lua` | Reads each quest's `questID` from the quest log and stores it in the snapshot and the live state pages. |
| 2 | `overlay/src/saved_vars.cpp`, `overlay/src/combat_insight.cpp`, `overlay/src/bot_router.cpp` | The HUD reads the ids and writes `[#id]` after each quest title in the context block. |
| 3 | Hermes profile, for example [hermesvale-jaina](https://github.com/noblebrown-69/hermesvale-jaina) | Looks the quest up in its local Questie Forever index, by id first and then by name. |
| 4 | `scripts/quest_update.py` in the Hermes profile | Rebuilds the index when the game client or QuestieDB changes. |

## 1. The addon records the quest id

The addon snapshots the quest log with `C_QuestLog`, including each entry's `questID`, into `HermesValeDB` in its SavedVariables. Between snapshots, it also sends live quest state through the pixel strip just ahead of a question: `Q|<questID>|<complete>|<counts>` lines, with the title and objectives the first time a quest is seen. The addon stays read-only: it makes no network calls and writes nothing except its own SavedVariables.

## 2. The HUD writes the id into the context

The HUD reads the quest ids from the SavedVariables snapshot and updates quest progress from the live `Q|` lines. Since v0.5.2, every quest that has an id carries it in the context block sent with each question:

```
Active quests (3):
- Lost in Battle [#4921] [L20]: 6/15 Defias Trapper
```

`hermesvale --context` prints the context block a question would carry, which is the easiest way to check that the ids are there.

## 3. The Hermes profile looks the quest up

The HUD does not look quests up itself. It sends the question and context to the selected Hermes profile, and the profile does the lookup. In the [hermesvale-jaina](https://github.com/noblebrown-69/hermesvale-jaina) profile, the lookup uses a quest id written as `[#id]` first, then the quest name, then a close spelling. It reads a local SQLite index built from Questie's WoW Forever database (QuestieDB), keyed by the Forever quest id. The quest card gives the giver and turn-in with coordinates, objectives, prerequisites, follow-ups and rewards, and links to the quest's Wowhead Forever page, `https://www.wowhead.com/forever/quest=<id>`.

Any Hermes profile can use the ids the same way; a profile without a quest index simply sees the ids in the context.

## 4. The updater keeps the index current

Game patches and new QuestieDB releases change quests. The quest updater in the Jaina profile keeps its index current:

- It checks daily at about 06:40, and as soon as the client build in the game's `.build.info` changes.
- It uses the installed QuestieDB addon when that is at least as new as the index, and otherwise the latest stable QuestieDB Forever release on GitHub, checked against its SHA-256. It never downgrades.
- It rebuilds the index, reapplies the profile's corrections and compares the result with the old index. If more than 10% of quests would disappear, more than half would change, or the data format moved, the old index stays. The last two indexes are kept for rollback.
- It writes a short changelog the bot can search, and a review file for changes that need a human look.

Setup, commands and troubleshooting are documented in [hermesvale-jaina's docs/QUEST-DATA.md](https://github.com/noblebrown-69/hermesvale-jaina/blob/main/docs/QUEST-DATA.md).

## Why the Classic Wowhead lookup was removed

Before v0.5.2, the HUD could fetch quest pages from Wowhead automatically. Those pages were Wowhead's Classic database. WoW Forever is not Classic: quest ids, quest text, NPCs and drop data can differ, so a Classic page could hand the bot details that are wrong for Forever. v0.5.2 removed that automatic lookup (`auto_wowhead` and `--wowhead` are retired) and sends quest ids instead, so the bot can use Forever data keyed by the same ids. The manual `/quest` and `/wowhead` commands now give Wowhead Forever links.

## Where the updater lives, and why

The updater is part of the Hermes bot template, [hermesvale-jaina](https://github.com/noblebrown-69/hermesvale-jaina), not of HermesVale. It belongs with the Hermes profile because the profile owns the quest index, the corrections and the knowledge files the updater writes. The HUD is a C++ overlay that sends questions and context; it should not run Python or manage another program's data. HermesVale's part of the pipeline ends at putting `[#id]` in the context. This repository does not carry a copy of the updater.
