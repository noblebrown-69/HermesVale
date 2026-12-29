-- HermesVale companion addon
-- Read-only. Records a snapshot of the player into HermesValeDB
-- (SavedVariables) so the desktop overlay can read it after /reload or logout.
-- Adds a HermesVale minimap button and an in-game quest panel fed by QuestData.lua.
-- No protected calls, no targeting, no network, and no link to the overlay
-- beyond the SavedVariables file the overlay already reads.

local VERSION = "0.5.2"
local PREFIX = "|cff57c7a6HermesVale|r: "

-- Must match the overlay's default show/hide hotkey (hud_hotkey in config.ini).
local HUD_HOTKEY = "Ctrl+Shift+H"
local HUD_START = "hermesvale --watch-wow"

local MAX_BAGS = 5          -- backpack (0) plus four equipped bags
local EQUIP_SLOTS = 19      -- head through tabard
local MAX_RESULTS = 12   -- rows created; layout shows as many as fit
-- LibDBIcon-style placement: the button center sits on the minimap ring
-- (half the minimap size plus a few pixels), like Questie's icon.
local MINIMAP_EDGE = 8
local DEFAULT_OPACITY = 30   -- percent; chat-window-like, see-through

-- Bots the HUD knows (synced from config.ini by --install-addon via BotList.lua).
-- Right-click the minimap button to cycle them, or use /hv bot <name>.
local DEFAULT_BOTS = {
    { id = "igrushka", name = "Igrushka" },
    { id = "demo",     name = "Demo / Offline" },
}
local BOTS = (type(_G.HermesValeBots) == "table" and #_G.HermesValeBots > 0)
    and _G.HermesValeBots
    or DEFAULT_BOTS

local HV = {}
_G.HermesVale = HV   -- exposed for the offline test harness
HV.HUD_HOTKEY = HUD_HOTKEY

-- Call fn(...) safely; returns nil if fn is missing or errors.
local function safe(fn, ...)
    if type(fn) ~= "function" then
        return nil
    end
    local ok, a, b, c, d = pcall(fn, ...)
    if not ok then
        return nil
    end
    return a, b, c, d
end

-- Returns v only when it is plain, readable data (WoW Forever can hand out secret values).
local function plain(v, kind)
    if type(issecretvalue) == "function" then
        local ok, secret = pcall(issecretvalue, v)
        if not ok or secret then return nil end
    end
    if type(v) == kind then return v end
end

local function trim(s)
    s = tostring(s or "")
    if type(strtrim) == "function" then
        return strtrim(s)
    end
    return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function db()
    if type(HermesValeDB) ~= "table" then
        HermesValeDB = {}
    end
    return HermesValeDB
end

-- ---------------------------------------------------------------- snapshot

-- UnitLevel lags during PLAYER_LEVEL_UP and can fall back to the login level
-- at logout, so the highest level seen in this session stands.
local seenLevel = 0
local function playerLevel(hint)
    local a, b = plain(safe(UnitLevel, "player"), "number") or 0, plain(hint, "number") or 0
    seenLevel = math.max(seenLevel, a, b)
    return seenLevel > 0 and seenLevel or nil
end

local function snapshotCharacter()
    local className, classFile = safe(UnitClass, "player")
    local faction = safe(UnitFactionGroup, "player")
    local raceName, raceFile = safe(UnitRace, "player")
    local sex
    local sexID = safe(UnitSex, "player")
    if sexID == 2 then
        sex = "male"
    elseif sexID == 3 then
        sex = "female"
    end
    return {
        name = safe(UnitName, "player"),
        realm = safe(GetRealmName),
        class = className,
        classFile = classFile,
        level = playerLevel(),
        faction = faction,
        race = raceName,
        raceFile = raceFile,
        sex = sex,
        xp = plain(safe(UnitXP, "player"), "number"),
        xpMax = plain(safe(UnitXPMax, "player"), "number"),
    }
end

local function snapshotZone()
    local mapID
    if C_Map then
        mapID = safe(C_Map.GetBestMapForUnit, "player")
    end
    local mapName
    if mapID and C_Map then
        local info = safe(C_Map.GetMapInfo, mapID)
        if type(info) == "table" then
            mapName = info.name
        end
    end
    local x, y
    if mapID and C_Map then
        local pos = safe(C_Map.GetPlayerMapPosition, mapID, "player")
        if pos and pos.GetXY then
            x, y = safe(pos.GetXY, pos)
        end
    end
    return {
        name = safe(GetZoneText),
        subzone = safe(GetSubZoneText),
        mapID = mapID,
        mapName = mapName,
        x = x and math.floor(x * 1000 + 0.5) / 10 or nil,
        y = y and math.floor(y * 1000 + 0.5) / 10 or nil,
    }
end

local function questObjectives(id)
    if not (id and C_QuestLog.GetQuestObjectives) then return nil end
    local rows, out = plain(safe(C_QuestLog.GetQuestObjectives, id), "table"), {}
    for i = 1, math.min(rows and #rows or 0, 8) do
        local o = rows[i]
        local text = type(o) == "table" and plain(o.text, "string")
        if text and text ~= "" then
            out[#out + 1] = { text = text, type = plain(o.type, "string"),
                have = plain(o.numFulfilled, "number"), need = plain(o.numRequired, "number"), done = o.finished == true }
        end
    end
    return #out > 0 and out or nil
end

local function snapshotQuests()
    local quests = {}
    local before = {}
    for _, q in ipairs(type(db().quests) == "table" and db().quests or {}) do
        if type(q) == "table" and q.questID then before[q.questID] = q end
    end
    if not (C_QuestLog and C_QuestLog.GetNumQuestLogEntries and C_QuestLog.GetInfo) then
        return quests
    end
    local count = safe(C_QuestLog.GetNumQuestLogEntries) or 0
    for i = 1, count do
        local info = safe(C_QuestLog.GetInfo, i)
        if type(info) == "table" and not info.isHeader and not info.isHidden then
            local complete
            if info.questID and C_QuestLog.IsComplete then
                complete = safe(C_QuestLog.IsComplete, info.questID) and true or false
            end
            local turnIn = plain(safe(GetQuestLogCompletionText, i), "string")
            quests[#quests + 1] = {
                title = info.title,
                questID = info.questID,
                level = info.level,
                complete = complete,
                -- The client can answer with no rows while logging out.
                objectives = questObjectives(info.questID) or (before[info.questID] and before[info.questID].objectives),
                turnIn = (turnIn and turnIn ~= "" and #turnIn <= 120) and turnIn or nil,
            }
        end
    end
    return quests
end

local function bagSlots(bag)
    if C_Container and C_Container.GetContainerNumSlots then
        return safe(C_Container.GetContainerNumSlots, bag) or 0
    end
    return safe(GetContainerNumSlots, bag) or 0
end

local function bagItemID(bag, slot)
    if C_Container and C_Container.GetContainerItemID then
        return safe(C_Container.GetContainerItemID, bag, slot)
    end
    return safe(GetContainerItemID, bag, slot)
end

local function snapshotBags()
    local total, used = 0, 0
    for bag = 0, MAX_BAGS - 1 do
        local slots = bagSlots(bag)
        total = total + slots
        for slot = 1, slots do
            if bagItemID(bag, slot) then
                used = used + 1
            end
        end
    end
    return {
        slots = total,
        used = used,
        free = total - used,
        money = safe(GetMoney),
    }
end

local function snapshotGear()
    local gear = {}
    for slot = 1, EQUIP_SLOTS do
        local itemID = safe(GetInventoryItemID, "player", slot)
        if itemID then
            gear[slot] = {
                itemID = itemID,
                link = safe(GetInventoryItemLink, "player", slot),
            }
        end
    end
    return gear
end

-- Cumulative XP and active seconds per zone for this character. The HUD
-- journals only the growth since it last looked.
local xpLast, xpZone, xpClock
function HV.TrackXP()
    local xp, max, level = plain(safe(UnitXP, "player"), "number"), plain(safe(UnitXPMax, "player"), "number"), playerLevel()
    local now, name = safe(time), safe(UnitName, "player")
    if not (xp and max and max > 0 and level and now and name) then return nil end
    local d = db()
    if type(d.xpLedger) ~= "table" then d.xpLedger = {} end
    if type(d.xpLedger[name]) ~= "table" then d.xpLedger[name] = {} end
    local book = d.xpLedger[name]
    local gain = 0
    if xpLast then
        if xp >= xpLast.xp and level == xpLast.level then gain = xp - xpLast.xp
        elseif level > xpLast.level or xp < xpLast.xp then gain = xpLast.max - xpLast.xp + xp end
        if gain < 0 then gain = 0 end
    end
    if xpZone and (gain > 0 or now - xpClock >= 30) then
        local row = book[xpZone]
        if type(row) ~= "table" then row = { xp = 0, secs = 0 } book[xpZone] = row end
        row.xp = (row.xp or 0) + gain
        row.secs = (row.secs or 0) + math.max(0, math.min(now - xpClock, 300))  -- longer gaps are AFK
        xpClock = now
    end
    xpClock = xpClock or now
    xpLast = { xp = xp, max = max, level = level }
    local zone = plain(safe(GetZoneText), "string")
    if zone and zone ~= "" then xpZone = zone end
    return book, xpZone
end

local function snapshot(reason)
    local d = db()
    HV.TrackXP()
    d.version = VERSION
    d.reason = reason
    d.updated = safe(time) or 0
    d.character = snapshotCharacter()
    d.zone = snapshotZone()
    d.quests = snapshotQuests()
    d.bags = snapshotBags()
    d.gear = snapshotGear()
    return d
end

-- ---------------------------------------------------------------- quest search

local function lower(s)
    return string.lower(tostring(s or ""))
end

-- Words of the query, lowercased. Apostrophes are kept ("mankrik's").
local STOP_WORDS = {
    where = true, is = true, are = true, the = true, who = true, what = true,
    at = true, ["in"] = true, to = true, a = true, of = true, my = true,
    how = true, ["do"] = true, i = true, ["for"] = true,
}

local function words(query)
    local out = {}
    for w in lower(trim(query)):gmatch("%S+") do
        w = w:gsub("^[%p]+", ""):gsub("[%p]+$", "")
        -- "where's" / "who's" count as question words, not search terms.
        if STOP_WORDS[w] or STOP_WORDS[(w:gsub("'s$", ""))] then
            w = ""
        end
        if w ~= "" then
            out[#out + 1] = w
        end
    end
    return out
end

local function haystack(e)
    local parts = { e.quest, e.npc, e.zone, e.note, e.role }
    if type(e.keywords) == "table" then
        for _, k in ipairs(e.keywords) do
            parts[#parts + 1] = k
        end
    end
    return lower(table.concat(parts, " "))
end

-- Returns matching entries (best first) and the total number of matches.
function HV.Search(query, limit)
    local data = HermesValeQuestData
    local results = {}
    if type(data) ~= "table" then
        return results, 0
    end
    local ws = words(query)
    if #ws == 0 then
        return results, 0
    end
    local scored = {}
    for i, e in ipairs(data) do
        if type(e) == "table" then
            local hay = haystack(e)
            local hits, score = 0, 0
            for _, w in ipairs(ws) do
                if hay:find(w, 1, true) then
                    hits = hits + 1
                    if lower(e.npc):find(w, 1, true) then score = score + 3 end
                    if lower(e.quest):find(w, 1, true) then score = score + 2 end
                end
            end
            -- Every word must match, so "mankrik wife" stays specific.
            if hits == #ws then
                scored[#scored + 1] = { entry = e, score = score, order = i }
            end
        end
    end
    table.sort(scored, function(a, b)
        if a.score ~= b.score then return a.score > b.score end
        return a.order < b.order
    end)
    for i = 1, math.min(#scored, limit or MAX_RESULTS) do
        results[i] = scored[i].entry
    end
    return results, #scored
end

-- "in your quest log", "complete", "turned in", or nil when unknown.
function HV.QuestStatus(entry)
    if type(entry) ~= "table" or not entry.questID then
        return nil
    end
    local id = entry.questID
    if C_QuestLog then
        if C_QuestLog.IsQuestFlaggedCompleted and safe(C_QuestLog.IsQuestFlaggedCompleted, id) then
            return "turned in"
        end
        if C_QuestLog.IsOnQuest and safe(C_QuestLog.IsOnQuest, id) then
            if C_QuestLog.IsComplete and safe(C_QuestLog.IsComplete, id) then
                return "in your quest log (complete)"
            end
            return "in your quest log"
        end
    end
    local d = HermesValeDB
    if type(d) == "table" and type(d.quests) == "table" then
        for _, q in ipairs(d.quests) do
            if q.questID == id or (q.title and entry.quest and lower(q.title) == lower(entry.quest)) then
                return q.complete and "in your quest log (complete)" or "in your quest log"
            end
        end
    end
    return nil
end

local ROLE_LABEL = { giver = "Quest giver", objective = "Objective", ["turn-in"] = "Turn-in" }

-- One display line per result, plus an optional second line.
function HV.FormatResult(e)
    local role = ROLE_LABEL[e.role or ""] or "NPC"
    local head = string.format("|cffffd100%s|r  |cffaaaaaa(%s)|r", tostring(e.quest or "?"), tostring(e.questID or "-"))
    local where = string.format("%s: |cff57c7a6%s|r - %s", role, tostring(e.npc or "?"), tostring(e.zone or "?"))
    if type(e.x) == "number" and type(e.y) == "number" then
        where = where .. string.format("  %.1f, %.1f", e.x, e.y)
    end
    local status = HV.QuestStatus(e)
    if status then
        where = where .. "  |cff8fbf6a[" .. status .. "]|r"
    end
    return head, where, e.note
end

function HV.PlayerLocation()
    local z = snapshotZone()
    local zone = z.name or z.mapName
    if not zone then
        return "Location unavailable"
    end
    if z.x and z.y then
        return string.format("You are in %s at %.1f, %.1f", zone, z.x, z.y)
    end
    return "You are in " .. zone
end

-- ---------------------------------------------------------------- hint text

function HV.TooltipLines()
    return {
        "|cff57c7a6HermesVale|r",
        "|cffffffffLeft-click|r to open the quest panel.",
        "|cffffffffDrag|r to move this button around the minimap.",
        "|cffffffffRight-click|r to switch which bot answers your questions.",
        " ",
        "|cff57c7a6Desktop HUD hotkey:|r |cffffffff" .. HUD_HOTKEY .. "|r",
        "Press |cffffffff" .. HUD_HOTKEY .. "|r to show or hide the HermesVale HUD.",
        "|cffaaaaaaThe HUD must be running: start it with|r",
        "|cffaaaaaa" .. HUD_START .. "  (or enable auto-start at login).|r",
        "|cffaaaaaaOn Wayland, bind a shortcut to: hermesvale --toggle|r",
    }
end

function HV.PanelHint()
    return "Press Enter to ask |cffffffff" .. HV.CurrentBot().name .. "|r in-game; the answer appears over this panel. Or |cffffffff" ..
        HUD_HOTKEY .. "|r for instant HUD replies. Right-click minimap to switch bots."
end

-- ---------------------------------------------------------------- chat-log bridge

local statusText

-- Outbound questions and dock markers are painted as pixels (pixel bridge).
-- Answers appear in the HUD's docked click-through box over this panel.
function HV.BotIndex()
    local i = tonumber(db().bot) or 1
    local saved = db().botId
    if type(saved) == "string" then
        for n, b in ipairs(BOTS) do
            if b.id == saved then return n end
        end
        return 1
    end
    if i < 1 or i > #BOTS then i = 1 end
    return i
end

local function rememberBot(i)
    db().bot = i
    db().botId = BOTS[i] and BOTS[i].id or nil
end

function HV.CurrentBot()
    return BOTS[HV.BotIndex()]
end

function HV.Bots()
    return BOTS
end

function HV.SetBots(list)
    if type(list) == "table" and #list > 0 then
        BOTS = list
    else
        BOTS = DEFAULT_BOTS
    end
    rememberBot(1)
    return BOTS
end

function HV.SelectBot(want)
    want = trim(want or "")
    if want == "" then return HV.CurrentBot() end
    local lc = string.lower(want)
    for i, b in ipairs(BOTS) do
        if string.lower(b.id) == lc or string.lower(b.name) == lc then
            rememberBot(i)
            return BOTS[i]
        end
    end
    -- Allow selecting any custom bot name from config.ini without reinstalling.
    local id = lc:gsub("[^%w_%-]", "")
    if id == "" then return HV.CurrentBot() end
    table.insert(BOTS, { id = id, name = want })
    rememberBot(#BOTS)
    return BOTS[#BOTS]
end

function HV.CycleBot()
    rememberBot(HV.BotIndex() % #BOTS + 1)
    local bot = HV.CurrentBot()
    if statusText then
        statusText:SetText("Questions go to |cff57c7a6" .. bot.name .. "|r. Press |cffffffff" .. HUD_HOTKEY .. "|r to ask on the HUD.")
    end
    -- "panel" is declared further down, so look the frame up by name here.
    local p = _G.HermesValePanel
    if p and p.hint then
        p.hint:SetText(HV.PanelHint())
    end
    return bot
end

local function hash32(s)
    local h = 5381
    for i = 1, #s do
        h = (h * 33 + string.byte(s, i)) % 4294967296
    end
    return h
end

local function answerKey(a)
    if type(a) ~= "table" then return "" end
    if type(a.tag) == "string" and a.tag ~= "" then return a.tag end
    return tostring(a.time or 0) .. ":" .. tostring(a.question or "")
end


-- ---------------------------------------------------------------- pixel bridge
-- Outbound questions and dock markers are painted as a strip of solid colour
-- cells along the top edge of the screen. The HUD reads those pixels. No chat.

local PB_CELL_PX = 8          -- target cell size in physical screen pixels
local PB_PAGE_BYTES = 180     -- payload bytes per page
local PB_PAGE_SECS = 0.45     -- how long each page stays on screen
local PB_REPEAT = 2           -- repeat the whole page run so a missed poll still lands

local function pbXor(a, b)
    local r, bitv = 0, 1
    while a > 0 or b > 0 do
        if a % 2 ~= b % 2 then r = r + bitv end
        a = math.floor(a / 2)
        b = math.floor(b / 2)
        bitv = bitv * 2
    end
    return r
end

local function pbCrc16(bytes)
    local crc = 0xFFFF
    for i = 1, #bytes do
        crc = pbXor(crc, bytes:byte(i) * 256)
        for _ = 1, 8 do
            if crc >= 0x8000 then
                crc = pbXor((crc * 2) % 65536, 0x1021)
            else
                crc = (crc * 2) % 65536
            end
        end
    end
    return crc
end

local function pbU16(v)
    v = math.max(0, math.min(65535, math.floor(v or 0)))
    return string.char(math.floor(v / 256), v % 256)
end

function HV.PixelRectBytes()
    local nx, ny, nw, nh = HV.ResultsRectNormalized()
    if not nx or not HV.DockEnabled() then
        return pbU16(0xFFFF) .. pbU16(0xFFFF) .. pbU16(0xFFFF) .. pbU16(0xFFFF)
    end
    local function q(v) return math.max(0, math.min(10000, math.floor(v * 10000 + 0.5))) end
    return pbU16(q(nx)) .. pbU16(q(ny)) .. pbU16(q(nw)) .. pbU16(q(nh))
end

-- Builds one frame (header + payload + crc) as a byte string.
function HV.PixelFrame(kind, seq, bot, page, pages, payload)
    local body = string.char(0xB6, 0x47, 1, kind, seq % 256, bot % 256, page, pages, #payload) .. payload
    local crc = pbCrc16(body)
    return body .. pbU16(crc)
end

-- Frame bytes -> list of cell values 0..7, with the 4-white/4-black preamble.
function HV.PixelCells(frame)
    local cells = { 7, 7, 7, 7, 0, 0, 0, 0 }
    local acc, bits = 0, 0
    for i = 1, #frame do
        acc = acc * 256 + frame:byte(i)
        bits = bits + 8
        while bits >= 3 do
            bits = bits - 3
            local div = 2 ^ bits
            cells[#cells + 1] = math.floor(acc / div) % 8
            acc = acc % div
        end
    end
    if bits > 0 then
        cells[#cells + 1] = (acc * 2 ^ (3 - bits)) % 8
    end
    return cells
end

local pbStrip, pbCells = nil, {}
local pbQueue = {}
local pbShowing = nil

local function pbScale()
    local s = UIParent and UIParent.GetEffectiveScale and safe(UIParent.GetEffectiveScale, UIParent)
    if type(s) ~= "number" or s <= 0 then s = 1 end
    return s
end

local function pbEnsureStrip()
    if pbStrip or type(CreateFrame) ~= "function" then return pbStrip end
    pbStrip = CreateFrame("Frame", "HermesValePixelStrip", UIParent)
    pbStrip:SetFrameStrata("TOOLTIP")
    if pbStrip.SetFrameLevel then pbStrip:SetFrameLevel(9000) end
    pbStrip:SetPoint("TOPLEFT", UIParent, "TOPLEFT", 0, 0)
    pbStrip:SetSize(UIParent:GetWidth() or 1024, 64)
    if pbStrip.EnableMouse then pbStrip:EnableMouse(false) end
    pbStrip:Hide()
    return pbStrip
end

function HV.PixelPaint(cells)
    local strip = pbEnsureStrip()
    if not strip then return false end
    local scale = pbScale()
    local cell = PB_CELL_PX / scale
    local screenW = type(GetScreenWidth) == "function" and safe(GetScreenWidth) or nil
    if type(screenW) ~= "number" or screenW <= 0 then
        screenW = UIParent.GetWidth and UIParent:GetWidth() or nil
    end
    if type(screenW) ~= "number" or screenW <= 0 then screenW = 1024 end
    local cols = math.max(9, math.floor(screenW / cell))
    local rows = math.ceil(#cells / cols)
    strip:SetSize(screenW, rows * cell)
    for i = 1, #cells do
        local t = pbCells[i]
        if not t then
            t = strip:CreateTexture(nil, "OVERLAY")
            pbCells[i] = t
        end
        local c = cells[i]
        local r = (c >= 4) and 1 or 0
        local g = (math.floor(c / 2) % 2 == 1) and 1 or 0
        local b = (c % 2 == 1) and 1 or 0
        t:SetColorTexture(r, g, b, 1)
        local col = (i - 1) % cols
        local row = math.floor((i - 1) / cols)
        t:ClearAllPoints()
        t:SetPoint("TOPLEFT", strip, "TOPLEFT", col * cell, -row * cell)
        t:SetSize(cell, cell)
        t:Show()
    end
    for i = #cells + 1, #pbCells do pbCells[i]:Hide() end
    strip:Show()
    return true
end

function HV.PixelClear()
    if pbStrip then pbStrip:Hide() end
end

local function pbNextSeq()
    db().pixelSeq = ((tonumber(db().pixelSeq) or 0) % 255) + 1
    return db().pixelSeq
end

-- Queues a message; payload is split into pages.
function HV.PixelSend(kind, botIndex, payload)
    local seq = pbNextSeq()
    payload = payload or ""
    local pages = math.max(1, math.ceil(#payload / PB_PAGE_BYTES))
    if pages > 255 then return false end
    local run = {}
    for p = 0, pages - 1 do
        local chunk = payload:sub(p * PB_PAGE_BYTES + 1, (p + 1) * PB_PAGE_BYTES)
        run[#run + 1] = HV.PixelCells(HV.PixelFrame(kind, seq, botIndex or 0, p, pages, chunk))
    end
    for _ = 1, PB_REPEAT do
        for _, cells in ipairs(run) do pbQueue[#pbQueue + 1] = cells end
    end
    return true
end

function HV.PixelTick(elapsed)
    if pbShowing then
        pbShowing.left = pbShowing.left - (elapsed or 0)
        if pbShowing.left > 0 then return end
        pbShowing = nil
    end
    local cells = table.remove(pbQueue, 1)
    if cells then
        HV.PixelPaint(cells)
        pbShowing = { left = PB_PAGE_SECS }
    else
        HV.PixelClear()
    end
end

function HV.NextTag()
    db().tagSeq = (tonumber(db().tagSeq) or 0) + 1
    local seed = tostring(db().tagSeq) .. ":" .. tostring(safe(time) or 0) .. ":" .. tostring(safe(UnitName, "player") or "")
    return string.format("%06x", hash32(seed) % 16777216)
end

function HV.Answers()
    if type(_G.HermesValeAnswers) == "table" then
        return _G.HermesValeAnswers
    end
    return {}
end

function HV.PendingQuestions()
    if type(db().pending) ~= "table" then db().pending = {} end
    return db().pending
end

function HV.HasPending()
    return #HV.PendingQuestions() > 0
end

function HV.IsNewAnswer(a)
    local k = answerKey(a)
    if k == "" then return false end
    local seen = db().seenAnswers
    return not (type(seen) == "table" and seen[k])
end

function HV.MarkAnswersSeen()
    local answers = HV.Answers()
    if #answers == 0 then return end
    if type(db().seenAnswers) ~= "table" then db().seenAnswers = {} end
    for _, a in ipairs(answers) do
        local k = answerKey(a)
        if k ~= "" then db().seenAnswers[k] = true end
    end
end

-- Drops pending entries whose tags have arrived in HermesValeAnswers.
-- Returns the number of unseen answers currently loaded.
function HV.SyncAnswers()
    local answers = HV.Answers()
    local answered = {}
    local newCount = 0
    for _, a in ipairs(answers) do
        if type(a) == "table" then
            if type(a.tag) == "string" and a.tag ~= "" then
                answered[string.lower(a.tag)] = true
            end
            if HV.IsNewAnswer(a) then newCount = newCount + 1 end
        end
    end
    local pend = HV.PendingQuestions()
    local kept = {}
    for _, p in ipairs(pend) do
        local tag = type(p) == "table" and type(p.tag) == "string" and string.lower(p.tag) or ""
        if tag == "" or not answered[tag] then
            kept[#kept + 1] = p
        end
    end
    db().pending = kept
    return newCount
end

function HV.FormatAnswers()
    local blocks = {}
    local pend = HV.PendingQuestions()
    for i = #pend, 1, -1 do
        local p = pend[i]
        if type(p) == "table" then
            blocks[#blocks + 1] = string.format("|cff57c7a6[Pending #%s]|r |cffffffff%s|r: %s",
                tostring(p.tag or ""), tostring(p.botName or p.bot or "Bot"), tostring(p.question or ""))
        end
    end
    local answers = HV.Answers()
    local shown = 0
    for i = #answers, 1, -1 do
        if shown >= 5 then break end
        local a = answers[i]
        if type(a) == "table" then
            local badge = HV.IsNewAnswer(a) and "|cff66dd88[NEW]|r " or ""
            local who = tostring(a.botName or a.bot or "Bot")
            local q = tostring(a.question or "")
            local ans = tostring(a.answer or "")
            blocks[#blocks + 1] = string.format("%s|cff57c7a6%s|r - |cffffffff%s|r\n|cffe8e0d5%s|r",
                badge, who, q, ans)
            shown = shown + 1
        end
    end
    return table.concat(blocks, "\n\n")
end

function HV.AskStatus(botName)
    local name = botName or HV.CurrentBot().name
    return name .. " usually answers in ~20-30s; the HUD shows it instantly."
end

-- Sends a tagged question over the private per-character channel and flushes
-- Logs/WoWChatLog.txt so the HUD picks it up. Returns (statusMsg, sentBool).
-- Paints a tagged question into the pixel strip. Returns (statusMsg, sentBool).
-- Live XP and quest counts, sent just ahead of a question, since
-- SavedVariables only reach the HUD on /reload. Kind 7; see combat_insight.cpp.
local lastLive
local LIVE_PAGES = 3          -- each page delays the question behind it
local function field(v, max) return (tostring(v or ""):gsub("[|\n]", " "):sub(1, max or 60)) end
function HV.LiveStatePayload()
    local book, zone = HV.TrackXP()
    local lines, size = {}, 0
    local function add(line)
        if size + #line + 1 > PB_PAGE_BYTES * LIVE_PAGES then return false end
        lines[#lines + 1], size = line, size + #line + 1
        return true
    end
    add(table.concat({ "S", plain(safe(UnitName, "player"), "string") or "", playerLevel() or 0,
        xpLast and xpLast.xp or 0, xpLast and xpLast.max or 0, field(zone or safe(GetZoneText)) }, "|"))
    local row = book and book[zone]
    if row then add(table.concat({ "X", row.xp, row.secs }, "|")) end
    local useful, changed = row ~= nil, false
    local head = table.concat(lines, "\n")
    local known = {}
    local quests = snapshotQuests()
    HV.liveSeen = HV.liveSeen or {}
    for _, q in ipairs(quests) do
        if q.questID and q.objectives then
            local counts = {}
            for i, o in ipairs(q.objectives) do counts[i] = o.have or 0 end
            local line = table.concat({ "Q", q.questID, q.complete and 1 or 0, table.concat(counts, ",") }, "|")
            local seen = HV.liveSeen[q.questID]
            if seen ~= line then
                local body = line
                if not seen then  -- the HUD's snapshot may predate this quest or its objectives
                    local o = q.objectives[1]
                    body = table.concat({ line, field(q.title, 50), field(o.type, 16), o.need or 0, field(o.text), #q.objectives }, "|")
                    for i = 2, #q.objectives do
                        o = q.objectives[i]
                        body = body .. "\n" .. table.concat({ "O", q.questID, i, field(o.type, 16), o.need or 0, field(o.text) }, "|")
                    end
                end
                known[#known + 1] = { line = line, body = body, id = q.questID, rank = q.complete and 1 or 0 }
            end
        end
    end
    table.sort(known, function(a, b) if a.rank ~= b.rank then return a.rank < b.rank end return a.id < b.id end)
    for _, k in ipairs(known) do
        if add(k.body) then HV.liveSeen[k.id], useful, changed = k.line, true, true end
    end
    if not useful or (head == lastLive and not changed) then return nil end
    lastLive = head
    return table.concat(lines, "\n")
end

function HV.SendLiveState()
    local ok, body = pcall(HV.LiveStatePayload)
    if not ok or not body then return false end
    return HV.PixelSend(7, 0, body)
end

-- One short page with just the level, so the HUD is right without a question.
function HV.SendLevel()
    local name, level = plain(safe(UnitName, "player"), "string"), playerLevel()
    if not (name and level) then return false end
    return HV.PixelSend(7, 0, table.concat({ "S", name, level, 0, 0, "" }, "|"))
end

function HV.SendQuestion(text)
    local q = trim(text)
    if q == "" then return nil, false end
    local bot = HV.CurrentBot()
    local tag = HV.NextTag()
    HV.SendLiveState()
    HV.PixelSend(1, HV.BotIndex(), HV.PixelRectBytes() .. q)
    local pend = q == "/debrief" and {} or HV.PendingQuestions()
    pend[#pend + 1] = {
        tag = tag,
        bot = bot.id,
        botName = bot.name,
        question = q,
        askedAt = safe(time) or 0,
    }
    while #pend > 20 do table.remove(pend, 1) end
    return "Sent to |cff57c7a6" .. bot.name .. "|r. The answer appears over this panel.", true
end

-- ---------------------------------------------------------------- panel

local panel, searchBox, resultLines, answerText

local function setShown(frame, shown)
    if not frame then return end
    if shown then
        if frame.Show then frame:Show() end
    else
        if frame.Hide then frame:Hide() end
    end
end

local function isShown(frame)
    if frame and frame.IsShown then
        return safe(frame.IsShown, frame) and true or false
    end
    return false
end

local function paint(frame, r, g, b, a)
    if not (frame and frame.CreateTexture) then return end
    local t = frame:CreateTexture(nil, "BACKGROUND")
    t:SetAllPoints(frame)
    if t.SetColorTexture then
        t:SetColorTexture(r, g, b, a)
    elseif t.SetTexture then
        t:SetTexture(r, g, b, a)
    end
    return t
end

local function font(fs, size)
    if fs and fs.SetFont then
        safe(fs.SetFont, fs, "Fonts\\FRIZQT__.TTF", size or 12, "")
    end
end

function HV.RefreshResults(query)
    if not resultLines then return end
    HV.SyncAnswers()
    local q = trim(query)
    local showAnswers = (q == "") and (HV.HasPending() or #HV.Answers() > 0)
    local results, total = {}, 0
    if showAnswers then
        for _, row in ipairs(resultLines) do
            row.hasResult = false
            setShown(row, false)
        end
        if answerText then
            answerText:SetText(HV.FormatAnswers())
            setShown(answerText, true)
        end
    else
        if answerText then setShown(answerText, false) end
        results, total = HV.Search(query)
        for i, row in ipairs(resultLines) do
            local e = results[i]
            row.hasResult = e ~= nil
            if e then
                local head, where, note = HV.FormatResult(e)
                row.head:SetText(head)
                row.where:SetText(where)
                row.note:SetText(note or "")
                setShown(row, true)
            else
                setShown(row, false)
            end
        end
    end
    local msg
    if showAnswers then
        if HV.HasPending() then
            local pend = HV.PendingQuestions()
            local last = pend[#pend]
            msg = HV.AskStatus(last and last.botName or HV.CurrentBot().name)
        else
            msg = "In-game answers loaded. Type to search quests or press Enter to ask |cff57c7a6" .. HV.CurrentBot().name .. "|r."
        end
    elseif q == "" then
        local n = type(HermesValeQuestData) == "table" and #HermesValeQuestData or 0
        msg = string.format("Type a question + Enter, or search %d bundled quests (e.g. Mankrik).", n)
    elseif total == 0 then
        msg = "No bundled match. Press Enter to ask |cff57c7a6" .. HV.CurrentBot().name .. "|r (or |cffffffff" .. HUD_HOTKEY .. "|r on the HUD)."
    else
        msg = string.format("%d match%s for \"%s\"%s", total, total == 1 and "" or "es", q,
            total > #results and string.format(" (showing %d)", #results) or "")
    end
    if statusText then
        statusText:SetText(msg .. "   |cff9c8d7a" .. HV.PlayerLocation() .. "|r")
    end
    HV.LayoutPanel()
    return results, total
end

local panelBg
local opacitySlider, showBox

function HV.Opacity()
    local v = tonumber(db().opacity)
    if not v then v = DEFAULT_OPACITY end
    if v < 0 then v = 0 elseif v > 100 then v = 100 end
    return v
end

function HV.SetOpacity(v)
    v = tonumber(v)
    if not v then return nil end
    if v < 0 then v = 0 elseif v > 100 then v = 100 end
    v = math.floor(v + 0.5)
    db().opacity = v
    if panelBg and panelBg.SetColorTexture then
        panelBg:SetColorTexture(0.02, 0.02, 0.02, v / 100)
    elseif panelBg and panelBg.SetTexture then
        panelBg:SetTexture(0.02, 0.02, 0.02, v / 100)
    end
    if opacitySlider and opacitySlider.SetValue and safe(opacitySlider.GetValue, opacitySlider) ~= v then
        opacitySlider:SetValue(v)
    end
    return v
end

local function shadow(fs)
    if fs and fs.SetShadowOffset then
        safe(fs.SetShadowOffset, fs, 1, -1)
        safe(fs.SetShadowColor, fs, 0, 0, 0, 0.9)
    end
end

-- Panel size limits and footer geometry (pure functions, tested offline).
local PANEL_MIN_W, PANEL_MIN_H = 320, 250
local PANEL_MAX_W, PANEL_MAX_H = 800, 760
local PANEL_W, PANEL_H = 380, 330
local ROW_H = 40
local RESULTS_TOP = 70
local CONTROLS_H = 28     -- bottom row: checkbox, opacity slider, resize grip
local FOOTER_GAP = 4

function HV.ClampPanelSize(w, h)
    w, h = tonumber(w) or PANEL_W, tonumber(h) or PANEL_H
    if w ~= w then w = PANEL_W end
    if h ~= h then h = PANEL_H end
    w = math.max(PANEL_MIN_W, math.min(PANEL_MAX_W, w))
    h = math.max(PANEL_MIN_H, math.min(PANEL_MAX_H, h))
    return math.floor(w + 0.5), math.floor(h + 0.5)
end

-- Rectangles in panel coordinates, origin bottom-left, y growing upward.
-- statusH and hintH are the rendered (wrapped) heights of those strings.
function HV.FooterLayout(w, h, statusH, hintH, hasPending)
    w, h = HV.ClampPanelSize(w, h)
    statusH = math.max(10, tonumber(statusH) or 12)
    hintH = math.max(10, tonumber(hintH) or 12)
    local textW = w - 28
    local L = { width = w, height = h }
    L.grip = { x = w - 17, y = 1, w = 16, h = 16 }
    L.slider = { x = w - 20 - 90, y = 8, w = 90, h = 12 }
    L.check = { x = 8, y = 4, w = 22, h = 22 }
    L.label = { x = 32, y = 7, w = math.max(20, L.slider.x - 6 - 32), h = 14 }
    L.hint = { x = 14, y = CONTROLS_H + 2, w = textW, h = hintH }
    L.status = { x = 14, y = L.hint.y + hintH + FOOTER_GAP, w = textW, h = statusH }
    if hasPending then
        L.getBtn = { x = 14, y = L.status.y + statusH + FOOTER_GAP, w = 110, h = 22 }
        L.footerTop = L.getBtn.y + L.getBtn.h + 6
    else
        L.footerTop = L.status.y + statusH + 6      -- top edge of the footer block
    end
    local avail = h - RESULTS_TOP - L.footerTop
    L.rows = math.max(0, math.min(MAX_RESULTS, math.floor(avail / ROW_H)))
    L.rowW = w - 28
    return L
end


-- ---------------------------------------------------------------- docked overlay

function HV.DockEnabled()
    local d = db()
    if d.dockEnabled == nil then return true end
    return d.dockEnabled and true or false
end

function HV.SetDockEnabled(on)
    local d = db()
    d.dockEnabled = on and true or false
    return d.dockEnabled
end

function HV.DockOffset()
    local d = db()
    return tonumber(d.dockOffsetX) or 0, tonumber(d.dockOffsetY) or 0
end

function HV.SetDockOffset(dx, dy)
    local x, y = tonumber(dx), tonumber(dy)
    if not x or not y or x ~= x or y ~= y then return nil, nil end
    x = math.max(-2000, math.min(2000, math.floor(x + 0.5)))
    y = math.max(-2000, math.min(2000, math.floor(y + 0.5)))
    local d = db()
    d.dockOffsetX, d.dockOffsetY = x, y
    return x, y
end

-- Computes the panel's results-area rect normalized to [0, 1] in top-left screen
-- coordinates (resolution- and UI-scale-independent). Returns nx, ny, nw, nh or nil.
function HV.ResultsRectNormalized(frameOverride)
    local f = frameOverride or panel
    if not f or not f.GetLeft or not f.GetTop or not f.GetWidth or not f.GetHeight then return nil end
    local left = safe(f.GetLeft, f)
    local top = safe(f.GetTop, f)
    local w = safe(f.GetWidth, f)
    local h = safe(f.GetHeight, f)
    if type(left) ~= "number" or type(top) ~= "number" or type(w) ~= "number" or type(h) ~= "number" then
        return nil
    end
    if w <= 0 or h <= 0 then return nil end
    local sw = (type(GetScreenWidth) == "function") and safe(GetScreenWidth) or nil
    local sh = (type(GetScreenHeight) == "function") and safe(GetScreenHeight) or nil
    if type(sw) ~= "number" or type(sh) ~= "number" or sw <= 0 or sh <= 0 then return nil end

    local pScale = (f.GetEffectiveScale and safe(f.GetEffectiveScale, f)) or 1
    if type(pScale) ~= "number" or pScale <= 0 then pScale = 1 end
    local uScale = (UIParent and UIParent.GetEffectiveScale and safe(UIParent.GetEffectiveScale, UIParent)) or 1
    if type(uScale) ~= "number" or uScale <= 0 then uScale = 1 end

    local screenW = sw * uScale
    local screenH = sh * uScale
    local L = HV.FooterLayout(w, h, 14, 14, HV.HasPending())
    local rx = left + 14
    local ryTop = top - RESULTS_TOP
    local rw = math.max(24, w - 28)
    local rh = math.max(24, h - RESULTS_TOP - L.footerTop)

    local nx = (rx * pScale) / screenW
    local ny = 1.0 - ((ryTop * pScale) / screenH)
    local nw = (rw * pScale) / screenW
    local nh = (rh * pScale) / screenH

    nx = math.max(0, math.min(1, nx))
    ny = math.max(0, math.min(1, ny))
    nw = math.max(0.02, math.min(1 - nx, nw))
    nh = math.max(0.02, math.min(1 - ny, nh))
    return nx, ny, nw, nh
end

-- Encodes the normalized results-area rect as "@xxxx,yyyy,wwww,hhhh" (0..10000).
function HV.EncodeResultsRect(frameOverride)
    local nx, ny, nw, nh = HV.ResultsRectNormalized(frameOverride)
    if not nx then return "" end
    local function q10k(v)
        return math.max(0, math.min(10000, math.floor(v * 10000 + 0.5)))
    end
    return string.format("@%d,%d,%d,%d", q10k(nx), q10k(ny), q10k(nw), q10k(nh))
end

-- Sends a dock control message through the pixel strip.
-- kind: 2 panel open, 3 panel close, 4 dock on, 5 dock off, 6 nudge.
function HV.SendControl(kind, payload)
    return HV.PixelSend(kind, 0, payload or "")
end

local function pbI16(v)
    v = math.floor((tonumber(v) or 0) + 0.5)
    if v < 0 then v = v + 65536 end
    return string.char(math.floor(v / 256) % 256, v % 256)
end

-- ---------------------------------------------------------------- auto combat log
-- LoggingCombat is rate limited (5 calls / 10 s, shared) and its read lags on
-- WoW Forever, which may also ignore a start right after a loading screen.
function HV.AutoLogEnabled() return db().autoLog ~= false end

function HV.StartCombatLog()
    if not HV.AutoLogEnabled() or type(LoggingCombat) ~= "function" then return false end
    local cvar = C_CVar and C_CVar.GetCVar or GetCVar
    local setCvar = C_CVar and C_CVar.SetCVar or SetCVar
    if tostring(safe(cvar, "advancedCombatLogging")) == "0" then safe(setCvar, "advancedCombatLogging", "1") end
    if safe(LoggingCombat) == true then return true end
    if not pcall(LoggingCombat, true) then
        print(PREFIX .. "could not start combat logging; type /combatlog.")
        return false
    end
    print(PREFIX .. "combat logging on for the HUD (/hv log turns auto logging off).")
    if C_Timer and C_Timer.After then
        for _, delay in ipairs({ 12, 30 }) do
            C_Timer.After(delay, function()
                if HV.AutoLogEnabled() and safe(LoggingCombat) == false then safe(LoggingCombat, true) end
            end)
        end
    end
    return true
end

function HV.SendPanelState(open)
    if not HV.DockEnabled() and open then return false end
    if open then
        local sent = HV.SendControl(2, HV.PixelRectBytes())
        HV.SendLiveState()
        return sent
    end
    return HV.SendControl(3, "")
end

local function stringHeight(fs, fallback)
    if fs and fs.GetStringHeight then
        local v = safe(fs.GetStringHeight, fs)
        if type(v) == "number" and v > 0 then return v end
    end
    return fallback
end

local function placeTop(fs, x, topFromBottom, panelH, width)
    if not fs then return end
    fs:ClearAllPoints()
    fs:SetPoint("TOPLEFT", panel, "TOPLEFT", x, topFromBottom - panelH)
    if width and fs.SetWidth then fs:SetWidth(width) end
end

function HV.LayoutPanel()
    if not panel then return nil end
    local w = panel.GetWidth and panel:GetWidth() or PANEL_W
    local h = panel.GetHeight and panel:GetHeight() or PANEL_H
    if type(w) ~= "number" then w = PANEL_W end
    if type(h) ~= "number" then h = PANEL_H end
    -- Measure wrapped heights at the current text width.
    local textW = HV.ClampPanelSize(w, h) - 28
    if panel.hint and panel.hint.SetWidth then panel.hint:SetWidth(textW) end
    if statusText and statusText.SetWidth then statusText:SetWidth(textW) end
    local hasPending = HV.HasPending()
    local L = HV.FooterLayout(w, h, stringHeight(statusText, 12), stringHeight(panel.hint, 22), hasPending)
    placeTop(statusText, L.status.x, L.status.y + L.status.h, h, L.status.w)
    placeTop(panel.hint, L.hint.x, L.hint.y + L.hint.h, h, L.hint.w)
    if getAnswerBtn then
        if hasPending and L.getBtn then
            getAnswerBtn:ClearAllPoints()
            getAnswerBtn:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", L.getBtn.x, L.getBtn.y)
            getAnswerBtn:SetSize(L.getBtn.w, L.getBtn.h)
            setShown(getAnswerBtn, true)
        else
            setShown(getAnswerBtn, false)
        end
    end
    if answerText and answerText.SetWidth then
        answerText:SetWidth(L.rowW)
    end
    if showBox then
        showBox:ClearAllPoints()
        showBox:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", L.check.x, L.check.y)
    end
    if panel.boxLabel then
        placeTop(panel.boxLabel, L.label.x, L.label.y + L.label.h, h, L.label.w)
    end
    if opacitySlider then
        opacitySlider:ClearAllPoints()
        opacitySlider:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", L.slider.x, L.slider.y)
    end
    if resultLines then
        for i, row in ipairs(resultLines) do
            row:SetSize(L.rowW, ROW_H)
            if row.note and row.note.SetWidth then row.note:SetWidth(L.rowW - 10) end
            if row.head and row.head.SetWidth then row.head:SetWidth(L.rowW) end
            if row.where and row.where.SetWidth then row.where:SetWidth(L.rowW - 8) end
            setShown(row, row.hasResult and i <= L.rows)
        end
    end
    panel.layout = L
    return L
end

function HV.SavePanelLayout()
    if not panel then return end
    local w = panel.GetWidth and panel:GetWidth()
    local h = panel.GetHeight and panel:GetHeight()
    if type(w) == "number" and type(h) == "number" then
        db().panelW, db().panelH = HV.ClampPanelSize(w, h)
    end
    local left = panel.GetLeft and safe(panel.GetLeft, panel)
    local top = panel.GetTop and safe(panel.GetTop, panel)
    local scale = panel.GetEffectiveScale and safe(panel.GetEffectiveScale, panel) or 1
    local uiScale = UIParent and UIParent.GetEffectiveScale and safe(UIParent.GetEffectiveScale, UIParent) or 1
    if type(left) == "number" and type(top) == "number" and type(scale) == "number" and type(uiScale) == "number" and uiScale > 0 then
        db().panelLeft = left * scale / uiScale
        db().panelTop = top * scale / uiScale
    end
end

local function makePanel()
    if panel or type(CreateFrame) ~= "function" then return panel end
    panel = CreateFrame("Frame", "HermesValePanel", UIParent)
    local w, h = HV.ClampPanelSize(db().panelW, db().panelH)
    panel:SetSize(w, h)
    if type(db().panelLeft) == "number" and type(db().panelTop) == "number" then
        panel:SetPoint("TOPLEFT", UIParent, "BOTTOMLEFT", db().panelLeft, db().panelTop)
    else
        panel:SetPoint("CENTER", UIParent, "CENTER", 0, 80)
    end
    panel:SetFrameStrata("DIALOG")
    panel:SetClampedToScreen(true)
    panel:SetMovable(true)
    panel:EnableMouse(true)
    panel:RegisterForDrag("LeftButton")
    if panel.SetResizable then panel:SetResizable(true) end
    if panel.SetResizeBounds then
        safe(panel.SetResizeBounds, panel, PANEL_MIN_W, PANEL_MIN_H, PANEL_MAX_W, PANEL_MAX_H)
    else
        if panel.SetMinResize then safe(panel.SetMinResize, panel, PANEL_MIN_W, PANEL_MIN_H) end
        if panel.SetMaxResize then safe(panel.SetMaxResize, panel, PANEL_MAX_W, PANEL_MAX_H) end
    end
    panel:SetScript("OnDragStart", function(self)
        if self.StartMoving then self:StartMoving() end
    end)
    panel:SetScript("OnDragStop", function(self)
        if self.StopMovingOrSizing then self:StopMovingOrSizing() end
        HV.SavePanelLayout()
    end)
    panel:SetScript("OnSizeChanged", function() HV.LayoutPanel() end)
    panelBg = paint(panel, 0.02, 0.02, 0.02, HV.Opacity() / 100)
    -- No heavy border: a faint one-pixel edge only, so the game shows through.
    if panel.SetBackdrop then
        safe(panel.SetBackdrop, panel, { edgeFile = "Interface\\Buttons\\WHITE8X8", edgeSize = 1 })
        if panel.SetBackdropBorderColor then safe(panel.SetBackdropBorderColor, panel, 0.85, 0.65, 0.34, 0.25) end
    end

    local title = panel:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
    title:SetPoint("TOPLEFT", panel, "TOPLEFT", 14, -12)
    title:SetText("|cff57c7a6HermesVale|r")
    shadow(title)

    local close = CreateFrame("Button", nil, panel, "UIPanelCloseButton")
    close:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -2, -2)

    searchBox = CreateFrame("EditBox", "HermesValeSearch", panel, "InputBoxTemplate")
    searchBox:SetSize(330, 22)
    searchBox:SetPoint("TOPLEFT", panel, "TOPLEFT", 20, -40)
    searchBox:SetPoint("RIGHT", panel, "RIGHT", -20, 0)
    searchBox:SetAutoFocus(false)
    searchBox:SetMaxLetters(200)
    searchBox:SetScript("OnTextChanged", function(self)
        HV.RefreshResults(self:GetText())
    end)
    searchBox:SetScript("OnEscapePressed", function(self) self:ClearFocus() end)
    -- Enter sends the question to the private channel and flushes the chat log.
    searchBox:SetScript("OnEnterPressed", function(self)
        local msg, sent = HV.SendQuestion(self:GetText())
        if sent and self.SetText then
            self:SetText("")
        end
        if msg and statusText then statusText:SetText(msg) end
        self:ClearFocus()
        HV.LayoutPanel()
    end)
    shadow(searchBox)

    resultLines = {}
    for i = 1, MAX_RESULTS do
        local row = CreateFrame("Frame", nil, panel)
        row:SetSize(350, ROW_H)
        row:SetPoint("TOPLEFT", panel, "TOPLEFT", 14, -RESULTS_TOP - (i - 1) * ROW_H)
        row.head = row:CreateFontString(nil, "OVERLAY", "GameFontNormal")
        row.head:SetPoint("TOPLEFT", row, "TOPLEFT", 0, 0)
        row.head:SetJustifyH("LEFT")
        row.where = row:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        row.where:SetPoint("TOPLEFT", row, "TOPLEFT", 8, -13)
        row.where:SetJustifyH("LEFT")
        row.note = row:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
        row.note:SetPoint("TOPLEFT", row, "TOPLEFT", 8, -25)
        row.note:SetJustifyH("LEFT")
        row.note:SetWidth(340)
        shadow(row.head)
        shadow(row.where)
        shadow(row.note)
        row.hasResult = false
        resultLines[i] = row
    end

    answerText = panel:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    answerText:SetPoint("TOPLEFT", panel, "TOPLEFT", 14, -RESULTS_TOP)
    answerText:SetJustifyH("LEFT")
    if answerText.SetJustifyV then answerText:SetJustifyV("TOP") end
    if answerText.SetWordWrap then answerText:SetWordWrap(true) end
    answerText:SetWidth(350)
    shadow(answerText)
    setShown(answerText, false)
    panel.answerText = answerText

    panel:SetScript("OnHide", function()
        HV.MarkAnswersSeen()
        if HV.DockEnabled() then
            HV.SendPanelState(false)
        end
    end)

    -- Footer, bottom to top: controls row (checkbox, slider, grip), hint, status.
    -- Every footer string is anchored by its TOP so wrapped lines grow downward
    -- into space reserved by HV.LayoutPanel, never into the line above.
    statusText = panel:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    statusText:SetJustifyH("LEFT")
    if statusText.SetWordWrap then statusText:SetWordWrap(true) end
    shadow(statusText)

    local hint = panel:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    hint:SetJustifyH("LEFT")
    if hint.SetWordWrap then hint:SetWordWrap(true) end
    font(hint, 10)
    hint:SetText(HV.PanelHint())
    shadow(hint)
    panel.hint = hint

    -- Opacity slider, saved per account in SavedVariables.
    local slider = CreateFrame("Slider", "HermesValeOpacity", panel)
    slider:SetOrientation("HORIZONTAL")
    slider:SetSize(90, 12)
    slider:SetMinMaxValues(0, 100)
    slider:SetValueStep(5)
    if slider.SetObeyStepOnDrag then slider:SetObeyStepOnDrag(true) end
    local track = slider.CreateTexture and slider:CreateTexture(nil, "BACKGROUND")
    if track then
        track:SetAllPoints(slider)
        if track.SetColorTexture then track:SetColorTexture(1, 1, 1, 0.18) end
    end
    if slider.SetThumbTexture then
        slider:SetThumbTexture("Interface\\Buttons\\UI-SliderBar-Button-Horizontal")
    end
    slider:SetScript("OnValueChanged", function(_, v)
        if math.floor(v + 0.5) ~= HV.Opacity() then HV.SetOpacity(v) end
    end)
    opacitySlider = slider

    -- Settings checkbox: the only way to hide the minimap button.
    local box = CreateFrame("CheckButton", "HermesValeShowMinimap", panel, "UICheckButtonTemplate")
    box:SetSize(22, 22)
    box:SetScript("OnClick", function(self)
        local checked = self.GetChecked and self:GetChecked()
        HV.SetMinimapHidden(not checked)
    end)
    showBox = box
    local boxLabel = panel:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    boxLabel:SetJustifyH("LEFT")
    font(boxLabel, 10)
    boxLabel:SetText("Minimap button")
    shadow(boxLabel)
    panel.boxLabel = boxLabel

    -- Resize grip, bottom-right corner.
    local grip = CreateFrame("Button", "HermesValeResizeGrip", panel)
    grip:SetSize(16, 16)
    grip:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -1, 1)
    grip:SetFrameLevel((panel.GetFrameLevel and panel:GetFrameLevel() or 1) + 5)
    for i = 0, 2 do
        local line = grip.CreateTexture and grip:CreateTexture(nil, "OVERLAY")
        if line then
            line:SetSize(12 - i * 4, 1)
            line:SetPoint("BOTTOMRIGHT", grip, "BOTTOMRIGHT", -3 - i * 0, -3)
            if line.SetColorTexture then line:SetColorTexture(0.85, 0.65, 0.34, 0.7) end
            if line.SetRotation then line:SetRotation(math.rad(45)) end
        end
    end
    grip:SetScript("OnMouseDown", function()
        -- Anchor by the top-left so sizing from the bottom-right keeps it fixed.
        local left = panel.GetLeft and safe(panel.GetLeft, panel)
        local top = panel.GetTop and safe(panel.GetTop, panel)
        if left and top then
            panel:ClearAllPoints()
            panel:SetPoint("TOPLEFT", UIParent, "BOTTOMLEFT", left, top)
        end
        if panel.StartSizing then panel:StartSizing("BOTTOMRIGHT") end
    end)
    grip:SetScript("OnMouseUp", function()
        if panel.StopMovingOrSizing then panel:StopMovingOrSizing() end
        local cw, ch = HV.ClampPanelSize(panel.GetWidth and panel:GetWidth(), panel.GetHeight and panel:GetHeight())
        panel:SetSize(cw, ch)
        HV.SavePanelLayout()
        HV.LayoutPanel()
    end)
    panel.grip = grip

    -- Let Escape close the panel like other Blizzard windows.
    if type(UISpecialFrames) == "table" then
        table.insert(UISpecialFrames, "HermesValePanel")
    end
    panel:Hide()
    HV.LayoutPanel()
    panel:SetScript("OnShow", function()
        if HV.DockEnabled() then
            HV.SendPanelState(true)
        end
    end)
    return panel
end

function HV.TogglePanel(show)
    local p = makePanel()
    if not p then return end
    local want = show
    if want == nil then want = not isShown(p) end
    setShown(p, want)
    if want then
        HV.RefreshResults(searchBox and searchBox:GetText() or "")
        if searchBox and searchBox.SetFocus then searchBox:SetFocus() end
    end
end

function HV.RunSearch(query)
    HV.TogglePanel(true)
    if searchBox and searchBox.SetText then
        searchBox:SetText(query or "")
    end
    return HV.RefreshResults(query or "")
end

-- ---------------------------------------------------------------- minimap button

local mmButton

function HV.MinimapRadius()
    local w = Minimap and Minimap.GetWidth and safe(Minimap.GetWidth, Minimap) or nil
    local h = Minimap and Minimap.GetHeight and safe(Minimap.GetHeight, Minimap) or nil
    if type(w) ~= "number" or w <= 0 then w = 140 end
    if type(h) ~= "number" or h <= 0 then h = w end
    return math.min(w, h) / 2 + MINIMAP_EDGE
end

local function placeButton(angle)
    if not (mmButton and Minimap) then return end
    local a = math.rad(angle or 200)
    local r = HV.MinimapRadius()
    mmButton:ClearAllPoints()
    mmButton:SetPoint("CENTER", Minimap, "CENTER", math.cos(a) * r, math.sin(a) * r)
end

local function dragUpdate()
    if not (Minimap and Minimap.GetCenter and GetCursorPosition) then return end
    local mx, my = Minimap:GetCenter()
    local cx, cy = GetCursorPosition()
    local scale = (Minimap.GetEffectiveScale and Minimap:GetEffectiveScale()) or 1
    if not (mx and cx) then return end
    cx, cy = cx / scale, cy / scale
    local angle = math.deg(math.atan2(cy - my, cx - mx))
    db().minimapAngle = angle
    placeButton(angle)
end

local function showTooltip(self)
    if not GameTooltip then return end
    GameTooltip:SetOwner(self, "ANCHOR_LEFT")
    for i, line in ipairs(HV.TooltipLines()) do
        if i == 1 then
            GameTooltip:SetText(line)
        else
            GameTooltip:AddLine(line, 1, 1, 1, true)
        end
    end
    GameTooltip:Show()
end

local function makeMinimapButton()
    if mmButton or type(CreateFrame) ~= "function" or not Minimap then return mmButton end
    mmButton = CreateFrame("Button", "HermesValeMinimapButton", Minimap)
    mmButton:SetSize(31, 31)
    mmButton:SetFrameStrata("MEDIUM")
    mmButton:SetFrameLevel(8)
    mmButton:RegisterForClicks("LeftButtonUp", "RightButtonUp")
    mmButton:RegisterForDrag("LeftButton")
    mmButton:SetMovable(true)

    local icon = mmButton:CreateTexture(nil, "BACKGROUND")
    icon:SetSize(20, 20)
    icon:SetPoint("CENTER", mmButton, "CENTER", 0, 1)
    icon:SetTexture("Interface\\Icons\\INV_Misc_Head_Dragon_Black")
    if icon.SetTexCoord then icon:SetTexCoord(0.08, 0.92, 0.08, 0.92) end

    local border = mmButton:CreateTexture(nil, "OVERLAY")
    border:SetSize(53, 53)
    border:SetPoint("TOPLEFT", mmButton, "TOPLEFT", 0, 0)
    border:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")

    mmButton:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight")

    mmButton:SetScript("OnClick", function(_, button)
        if button == "RightButton" then
            local bot = HV.CycleBot()
            print(PREFIX .. "questions now go to " .. bot.name .. ".")
        else
            HV.TogglePanel()
        end
    end)
    mmButton:SetScript("OnDragStart", function(self)
        self:SetScript("OnUpdate", dragUpdate)
        if GameTooltip then GameTooltip:Hide() end
    end)
    mmButton:SetScript("OnDragStop", function(self)
        self:SetScript("OnUpdate", nil)
    end)
    mmButton:SetScript("OnEnter", showTooltip)
    mmButton:SetScript("OnLeave", function()
        if GameTooltip then GameTooltip:Hide() end
    end)

    placeButton(db().minimapAngle or 200)
    setShown(mmButton, not db().minimapHidden)
    -- Follow minimap size changes (scale, zoom layouts) so the button stays on the edge.
    if Minimap.HookScript then
        safe(Minimap.HookScript, Minimap, "OnSizeChanged", function() placeButton(db().minimapAngle or 200) end)
    end
    return mmButton
end

function HV.SetMinimapHidden(hidden)
    local b = makeMinimapButton()
    db().minimapHidden = hidden and true or false
    if b then
        placeButton(db().minimapAngle or 200)
        setShown(b, not hidden)
    end
    if showBox and showBox.SetChecked then showBox:SetChecked(not hidden) end
end

-- /hv minimap always restores the button at its saved position.
function HV.ToggleMinimap()
    local b = makeMinimapButton()
    if not b then
        print(PREFIX .. "minimap button unavailable on this client.")
        return
    end
    HV.SetMinimapHidden(false)
    print(PREFIX .. "minimap button shown.")
end

-- ---------------------------------------------------------------- chat commands

local function printStatus()
    local d = HermesValeDB
    if type(d) ~= "table" or not d.character then
        print(PREFIX .. "no snapshot yet. Try /hv snapshot")
        return
    end
    local c, z = d.character, d.zone or {}
    print(PREFIX .. string.format("%s-%s, level %s %s, in %s",
        tostring(c.name), tostring(c.realm), tostring(c.level),
        tostring(c.class), tostring(z.name)))
    print(PREFIX .. string.format("%d quests, %d/%d bag slots used, last snapshot: %s",
        #(d.quests or {}), (d.bags and d.bags.used) or 0,
        (d.bags and d.bags.slots) or 0, tostring(d.reason)))
end

local function printHelp()
    print(PREFIX .. "commands:")
    print("  /hv               open or close the panel and search bundled quests; ask the bot on the HUD with " .. HUD_HOTKEY)
    print("  /hv find <text>   search bundled quest help, e.g. /hv find Mankrik")
    print("  /hv minimap       restore the HermesVale minimap button")
    print("  /hv bot [name] show or choose the active Hermes bot")
    print("  /hv opacity <0-100> set the panel background opacity")
    print("  /hv dock on|off   toggle the docked click-through answer box")
    print("  /hv dock nudge <x> <y> nudge the docked answer box in pixels")
    print("  /hv ask <question> show how to ask the selected bot (press " .. HUD_HOTKEY .. " and type on the HUD)")
    print("  /hv log [on|off]  toggle automatic combat logging for the HUD")
    print("  /hv debrief       have the bot review this session and remember its lessons")
    print("  /hv status        show the latest snapshot status")
    print("  /hv snapshot      record a fresh snapshot now")
    print("  /hv help          show this help")
    print("  /hermesvale        same as /hv")
    print("  Desktop HUD: press " .. HUD_HOTKEY .. " to show or hide it.")
end

local function handleCommand(msg)
    msg = trim(msg)
    local cmd, rest = msg:match("^(%S*)%s*(.-)$")
    cmd = string.lower(cmd or "")
    if cmd == "" then
        HV.TogglePanel()
    elseif cmd == "find" or cmd == "search" then
        HV.RunSearch(rest)
    elseif cmd == "minimap" then
        HV.ToggleMinimap()
    elseif cmd == "opacity" then
        local v = HV.SetOpacity(rest)
        if v then print(PREFIX .. "panel opacity " .. v .. "%.")
        else print(PREFIX .. "panel opacity is " .. HV.Opacity() .. "%. Use /hv opacity <0-100>.") end
    elseif cmd == "dock" then
        local sub, args = trim(rest):match("^(%S*)%s*(.-)$")
        sub = string.lower(sub or "")
        if sub == "on" then
            HV.SetDockEnabled(true)
            HV.SendControl(4, HV.PixelRectBytes())
            print(PREFIX .. "docked answer box enabled.")
        elseif sub == "off" then
            HV.SetDockEnabled(false)
            HV.SendControl(5, "")
            print(PREFIX .. "docked answer box disabled.")
        elseif sub == "nudge" then
            local xs, ys = trim(args):match("^(%S+)%s+(%S+)$")
            local nx, ny = HV.SetDockOffset(xs, ys)
            if nx then
                HV.SendControl(6, pbI16(nx) .. pbI16(ny))
                print(PREFIX .. "dock nudge set to " .. nx .. ", " .. ny .. " px.")
            else
                local cx, cy = HV.DockOffset()
                print(PREFIX .. "dock nudge is " .. cx .. ", " .. cy .. " px. Use /hv dock nudge <x> <y>.")
            end
        else
            local cx, cy = HV.DockOffset()
            print(PREFIX .. "dock is " .. (HV.DockEnabled() and "on" or "off") ..
                  " (nudge " .. cx .. ", " .. cy .. " px). Use /hv dock on|off or /hv dock nudge <x> <y>.")
        end
    elseif cmd == "bot" then
        HV.SelectBot(rest)
        print(PREFIX .. "questions go to " .. HV.CurrentBot().name .. ". Right-click the minimap button to switch.")
    elseif cmd == "ask" then
        local msg = HV.SendQuestion(rest)
        if msg then print(PREFIX .. msg) end
    elseif cmd == "log" then
        local sub = string.lower(trim(rest))
        local on = (sub == "on") or (sub ~= "off" and not HV.AutoLogEnabled())
        local was = HV.AutoLogEnabled()
        db().autoLog = on
        if on then
            if was or safe(LoggingCombat) == true then print(PREFIX .. "auto combat logging is on.") end
            HV.StartCombatLog()
        else
            safe(LoggingCombat, false)
            print(PREFIX .. "auto combat logging off, and combat logging stopped.")
        end
    elseif cmd == "debrief" then
        HV.SendQuestion("/debrief")
        print(PREFIX .. "asked " .. HV.CurrentBot().name .. " for a session debrief.")
    elseif cmd == "status" then
        printStatus()
    elseif cmd == "snapshot" then
        snapshot("command")
        print(PREFIX .. "snapshot recorded.")
        printStatus()
    elseif cmd == "help" then
        printHelp()
    else
        -- "/hv Mankrik" searches directly.
        HV.RunSearch(msg)
    end
end

SLASH_HERMESVALE1 = "/hv"
SLASH_HERMESVALE2 = "/hermesvale"
SlashCmdList.HERMESVALE = handleCommand

-- ---------------------------------------------------------------- events

local pending = false
local frame = CreateFrame("Frame")

local function scheduleSnapshot(reason)
    if pending then
        return
    end
    pending = true
    if C_Timer and C_Timer.After then
        C_Timer.After(1, function()
            pending = false
            snapshot(reason)
        end)
    else
        pending = false
        snapshot(reason)
    end
end

frame:RegisterEvent("PLAYER_LOGIN")
frame:RegisterEvent("PLAYER_ENTERING_WORLD")
frame:RegisterEvent("ZONE_CHANGED_NEW_AREA")
frame:RegisterEvent("QUEST_LOG_UPDATE")
frame:RegisterEvent("PLAYER_LOGOUT")
frame:RegisterEvent("PLAYER_XP_UPDATE")
frame:RegisterEvent("PLAYER_LEVEL_UP")

frame:SetScript("OnEvent", function(_, event, arg1)
    if event == "PLAYER_LEVEL_UP" then
        playerLevel(arg1)
        snapshot("levelup")
        HV.SendLevel()
    elseif event == "PLAYER_XP_UPDATE" then
        HV.TrackXP()
    elseif event == "PLAYER_LOGOUT" then
        snapshot("logout")
    elseif event == "PLAYER_LOGIN" then
        scheduleSnapshot("login")
        if C_Timer and C_Timer.After then C_Timer.After(8, HV.SendLevel) end   -- once the HUD is watching
        if db().layout ~= 5 then
            db().layout = 5
            db().minimapHidden = false
        end
        makeMinimapButton()
        makePanel()
        if showBox and showBox.SetChecked then showBox:SetChecked(not db().minimapHidden) end
        print(PREFIX .. "v" .. VERSION .. " loaded. Click the HermesVale minimap button or type /hv. HUD: " .. HUD_HOTKEY .. ".")
        HV.StartCombatLog()
    else
        scheduleSnapshot(event)
    end
end)

frame:SetScript("OnUpdate", function(_, elapsed) HV.PixelTick(elapsed) end)
