-- HermesVale bundled quest data (starter set).
--
-- Format
-- ------
-- HermesValeQuestData is a plain array. Each entry is a table:
--
--   quest     (string)  quest name, as shown in the quest log
--   questID   (number)  quest id (optional, used to show your quest-log status)
--   npc       (string)  the NPC or object the coordinates point to
--   role      (string)  "giver" (starts/ends the quest), "objective" (where the
--                       goal is), or "turn-in"
--   zone      (string)  zone name
--   x, y      (number)  map coordinates in that zone, 0-100
--   note      (string)  one short line of help (optional)
--   keywords  (array)   extra search words, e.g. nicknames (optional)
--   source    (string)  where the coordinates were checked (optional)
--
-- To extend: add another { ... } block below. Keep coordinates copied from a
-- source you checked; never guess them. Search matches any word of the query
-- against quest, npc, zone, note, and keywords (case-insensitive).
--
-- Sources: Wowhead Classic NPC pages (the map pins on each page), checked
-- 2026-12-28. Quest start/end NPCs were read from each Wowhead Classic quest
-- page. This file is original work under the repository's MIT license and does
-- not include data from Questie or other GPL databases.

HermesValeQuestData = {
    {
        quest = "Lost in Battle", questID = 4921,
        npc = "Mankrik", role = "giver",
        zone = "The Barrens", x = 52.0, y = 31.4,
        note = "Mankrik asks you to find his wife. She is the Beaten Corpse to the south.",
        keywords = { "mankrik's wife", "mankriks wife", "wife", "crossroads" },
        source = "https://www.wowhead.com/classic/npc=3432/mankrik",
    },
    {
        quest = "Lost in Battle", questID = 4921,
        npc = "Beaten Corpse (Mankrik's wife)", role = "objective",
        zone = "The Barrens", x = 49.2, y = 50.4,
        note = "Click the Beaten Corpse to find Mankrik's wife, then return to Mankrik.",
        keywords = { "mankrik", "mankrik's wife", "mankriks wife", "wife" },
        source = "https://www.wowhead.com/classic/npc=10668/beaten-corpse",
    },
    {
        quest = "Supplies for the Crossroads", questID = 5041,
        npc = "Thork", role = "giver",
        zone = "The Barrens", x = 51.4, y = 30.8,
        note = "Find and return the Crossroads' Supply Crates to Thork.",
        keywords = { "crossroads", "supply crates" },
        source = "https://www.wowhead.com/classic/npc=3429/thork",
    },
    {
        quest = "Raptor Thieves", questID = 869,
        npc = "Gazrog", role = "giver",
        zone = "The Barrens", x = 51.8, y = 30.2,
        note = "Bring 12 Raptor Heads to Gazrog at the Crossroads.",
        keywords = { "crossroads", "raptor heads" },
        source = "https://www.wowhead.com/classic/npc=3464/gazrog",
    },
    {
        quest = "A Threat Within", questID = 783,
        npc = "Deputy Willem", role = "giver",
        zone = "Elwynn Forest", x = 48.2, y = 42.8,
        note = "Sends you to speak with Marshal McBride.",
        keywords = { "northshire" },
        source = "https://www.wowhead.com/classic/npc=823/deputy-willem",
    },
    {
        quest = "A Threat Within", questID = 783,
        npc = "Marshal McBride", role = "turn-in",
        zone = "Elwynn Forest", x = 48.8, y = 41.6,
        note = "Turn in A Threat Within here.",
        keywords = { "northshire" },
        source = "https://www.wowhead.com/classic/npc=197/marshal-mcbride",
    },
}
