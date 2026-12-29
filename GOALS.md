# Goals

## v0.4.0 combat intelligence
1. Classic and WoW Forever v22 combat-log lines decode correctly, and a replay of a 2 MB log takes well under a second (`--self-test`, `--context`).
2. Output stays bounded: summary 600 characters, journal 8 KB, debrief 2600 characters (`--self-test`).
3. The automatic debrief fires at most once per session, and a real Hermes bot answers it with a successful memory tool call that changes MEMORY.md.
4. Idle HUD CPU and memory stay close to v0.3.2 on the same display and data.
