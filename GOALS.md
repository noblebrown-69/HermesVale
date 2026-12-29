# Goals

## v0.4.0 combat intelligence
1. Classic and WoW Forever v22 combat-log lines decode correctly, and a replay of a 2 MB log takes well under a second (`--self-test`, `--context`).
2. Output stays bounded: summary 600 characters, journal 8 KB, debrief 2600 characters (`--self-test`).
3. The automatic debrief fires at most once per session, and a real Hermes bot answers it with a successful memory tool call that changes MEMORY.md.
4. Idle HUD CPU and memory stay close to v0.3.2 on the same display and data.

## v0.4.1 live-session fixes
1. Kills landed only by group members never count as the player's or enter per-fight stats (`--self-test`, recorded sample).
2. A debrief reply that invents a death or a mob triggers one correction (`--self-test`).
3. Objectives for quests the snapshot lists without them arrive over the pixel bridge (`--self-test`, addon harness).
4. Every local Hermes question carries the voice rules for the snapshot's faction (`--self-test`).

## v0.5.0 live reviewer
1. The reviewer is off by default, and every finished answer, debrief and debrief retry is posted once without blocking the HUD (`--self-test`, mock Discord run).
2. No post exceeds 2000 characters and only the reviewer is pinged, on the first part (`--self-test`).
3. Only the configured reviewer's reply is accepted; at most 3 notes of 300 characters reach the next question, once (`--self-test`).
4. Nothing is polled while no review is pending, and idle CPU and memory stay close to v0.4.1 (`--self-test`, measured on one display).

## v0.5.2 quest ids and live level
1. Every quest with an id carries `[#id]` in the context block (`--self-test`).
2. The HUD makes no network requests to Wowhead; manual links point at Wowhead Forever (`--self-test`).
3. A level-up reaches the HUD view, context and journal at once, and neither a stale snapshot nor a restart undoes it (`--self-test`, addon harness).
