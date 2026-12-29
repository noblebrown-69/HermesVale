-- HermesVale companion addon
-- Read-only. Records a snapshot of the player into HermesValeDB
-- (SavedVariables) so the desktop overlay can read it after /reload or logout.
-- Adds a Grok minimap button and an in-game quest panel fed by QuestData.lua.
-- No protected calls, no targeting, no network, and no link to the overlay
-- beyond the SavedVariables file the overlay already reads.

local VERSION = "0.1.0"
local PREFIX = "|cff57c7a6HermesVale|r: "

-- Must match the overlay's default show/hide hotkey (hud_hotkey in config.ini).
local HUD_HOTKEY = "Ctrl+Shift+H"
local HUD_START = "hermesvale --watch-wow"

local MAX_BAGS = 5          -- backpack (0) plus four equipped bags
local EQUIP_SLOTS = 19      -- head through tabard
local MAX_RESULTS = 6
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

local function snapshotCharacter()
    local className, classFile = safe(UnitClass, "player")
    local faction = safe(UnitFactionGroup, "player")
    return {
        name = safe(UnitName, "player"),
        realm = safe(GetRealmName),
        class = className,
        classFile = classFile,
        level = safe(UnitLevel, "player"),
        faction = faction,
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

local function snapshotQuests()
    local quests = {}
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
            quests[#quests + 1] = {
                title = info.title,
                questID = info.questID,
                level = info.level,
                complete = complete,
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

local function snapshot(reason)
    local d = db()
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
    local where = string.format("%s: |cffd8a657%s|r - %s", role, tostring(e.npc or "?"), tostring(e.zone or "?"))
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
        "|cffd8a657HermesVale|r",
        "|cffffffffLeft-click|r to open the quest panel.",
        "|cffffffffDrag|r to move this button around the minimap.",
        "|cffffffffRight-click|r to switch which bot answers your questions.",
        " ",
        "|cffd8a657Desktop HUD hotkey:|r |cffffffff" .. HUD_HOTKEY .. "|r",
        "Press |cffffffff" .. HUD_HOTKEY .. "|r to show or hide the HermesVale HUD.",
        "|cffaaaaaaThe HUD must be running: start it with|r",
        "|cffaaaaaa" .. HUD_START .. "  (or enable auto-start at login).|r",
        "|cffaaaaaaOn Wayland, bind a shortcut to: hermesvale --toggle|r",
    }
end

function HV.PanelHint()
    return "Enter sends your question to |cffffffff" .. HV.CurrentBot().name .. "|r; the answer shows on the desktop HUD (" ..
        HUD_HOTKEY .. "). Right-click the minimap button to switch bots."
end

-- ---------------------------------------------------------------- chat-log bridge

local statusText

-- The addon cannot use the network. On Enter it whispers a tagged line to the
-- player's own character; with chat logging on, the client writes it to
-- Logs/WoWChatLog.txt, which the desktop HUD tails and sends to the bot.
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
        statusText:SetText("Asking |cffd8a657" .. bot.name .. "|r. Press Enter to send; the answer shows on the HUD.")
    end
    return bot
end

function HV.EnableChatLog()
    if type(LoggingChat) ~= "function" then return false end
    if not safe(LoggingChat) then safe(LoggingChat, true) end
    return safe(LoggingChat) and true or false
end

local function bridgeTarget()
    local name = safe(UnitName, "player")
    local realm = safe(GetRealmName)
    if name and realm and realm ~= "" then
        return name .. "-" .. (realm:gsub("%s+", ""))
    end
    return name
end

-- Sends the question through the chat log. Returns the status line to show.
function HV.SendQuestion(text)
    text = trim(text)
    if text == "" then return nil end
    text = text:gsub("|", "")
    local bot = HV.CurrentBot()
    local logging = HV.EnableChatLog()
    local target = bridgeTarget()
    if type(SendChatMessage) ~= "function" or not target then
        return "Could not send: chat is unavailable on this client."
    end
    local ok = pcall(SendChatMessage, "[HV:" .. bot.id .. "] " .. text, "WHISPER", nil, target)
    if not ok then
        return "Could not send the question. Try again."
    end
    local msg = "Sent to " .. bot.name .. ", answer on your HUD (" .. HUD_HOTKEY .. ")."
    if not logging then
        msg = msg .. " Chat logging is off: type /chatlog once."
    end
    return msg
end

-- ---------------------------------------------------------------- panel

local panel, searchBox, resultLines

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
    local results, total = HV.Search(query)
    for i, row in ipairs(resultLines) do
        local e = results[i]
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
    local q = trim(query)
    local msg
    if q == "" then
        local n = type(HermesValeQuestData) == "table" and #HermesValeQuestData or 0
        msg = string.format("Type a quest, NPC, or place, e.g. Mankrik. %d bundled entries.", n)
    elseif total == 0 then
        msg = "Press |cffffffffEnter|r to ask |cffd8a657" .. HV.CurrentBot().name .. "|r: answer on your HUD."
    else
        msg = string.format("%d match%s for \"%s\"%s", total, total == 1 and "" or "es", q,
            total > #results and string.format(" (showing %d)", #results) or "")
    end
    if statusText then
        statusText:SetText(msg .. "   |cff9c8d7a" .. HV.PlayerLocation() .. "|r")
    end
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

local function makePanel()
    if panel or type(CreateFrame) ~= "function" then return panel end
    panel = CreateFrame("Frame", "HermesValePanel", UIParent)
    panel:SetSize(380, 330)
    panel:SetPoint("CENTER", UIParent, "CENTER", 0, 80)
    panel:SetFrameStrata("DIALOG")
    panel:SetClampedToScreen(true)
    panel:SetMovable(true)
    panel:EnableMouse(true)
    panel:RegisterForDrag("LeftButton")
    panel:SetScript("OnDragStart", function(self) self:StartMoving() end)
    panel:SetScript("OnDragStop", function(self) self:StopMovingOrSizing() end)
    panelBg = paint(panel, 0.02, 0.02, 0.02, HV.Opacity() / 100)
    -- No heavy border: a faint one-pixel edge only, so the game shows through.
    if panel.SetBackdrop then
        safe(panel.SetBackdrop, panel, { edgeFile = "Interface\\Buttons\\WHITE8X8", edgeSize = 1 })
        if panel.SetBackdropBorderColor then safe(panel.SetBackdropBorderColor, panel, 0.85, 0.65, 0.34, 0.25) end
    end

    local title = panel:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
    title:SetPoint("TOPLEFT", panel, "TOPLEFT", 14, -12)
    title:SetText("|cffd8a657HermesVale|r")
    shadow(title)

    local close = CreateFrame("Button", nil, panel, "UIPanelCloseButton")
    close:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -2, -2)

    searchBox = CreateFrame("EditBox", "HermesValeSearch", panel, "InputBoxTemplate")
    searchBox:SetSize(330, 22)
    searchBox:SetPoint("TOPLEFT", panel, "TOPLEFT", 20, -40)
    searchBox:SetAutoFocus(false)
    searchBox:SetMaxLetters(200)
    searchBox:SetScript("OnTextChanged", function(self)
        HV.RefreshResults(self:GetText())
    end)
    searchBox:SetScript("OnEscapePressed", function(self) self:ClearFocus() end)
    -- Enter is a hardware event, so the whisper it sends is allowed.
    searchBox:SetScript("OnEnterPressed", function(self)
        local msg = HV.SendQuestion(self:GetText())
        if msg and statusText then statusText:SetText(msg) end
        self:ClearFocus()
    end)
    shadow(searchBox)

    resultLines = {}
    for i = 1, MAX_RESULTS do
        local row = CreateFrame("Frame", nil, panel)
        row:SetSize(350, 40)
        row:SetPoint("TOPLEFT", panel, "TOPLEFT", 14, -70 - (i - 1) * 40)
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
        resultLines[i] = row
    end

    statusText = panel:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    statusText:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", 14, 34)
    statusText:SetWidth(352)
    statusText:SetJustifyH("LEFT")
    shadow(statusText)

    local hint = panel:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    hint:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", 36, 10)
    hint:SetWidth(240)
    hint:SetJustifyH("LEFT")
    font(hint, 10)
    hint:SetText(HV.PanelHint())
    shadow(hint)
    panel.hint = hint

    -- Opacity slider, saved per account in SavedVariables.
    local slider = CreateFrame("Slider", "HermesValeOpacity", panel)
    slider:SetOrientation("HORIZONTAL")
    slider:SetSize(90, 12)
    slider:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -14, 12)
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
    box:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", 10, 6)
    box:SetScript("OnClick", function(self)
        local checked = self.GetChecked and self:GetChecked()
        HV.SetMinimapHidden(not checked)
    end)
    showBox = box

    -- Let Escape close the panel like other Blizzard windows.
    if type(UISpecialFrames) == "table" then
        table.insert(UISpecialFrames, "HermesValePanel")
    end
    panel:Hide()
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
    local a = math.rad(angle or 160)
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

    placeButton(db().minimapAngle or 160)
    setShown(mmButton, not db().minimapHidden)
    -- Follow minimap size changes (scale, zoom layouts) so the button stays on the edge.
    if Minimap.HookScript then
        safe(Minimap.HookScript, Minimap, "OnSizeChanged", function() placeButton(db().minimapAngle or 160) end)
    end
    return mmButton
end

function HV.SetMinimapHidden(hidden)
    local b = makeMinimapButton()
    db().minimapHidden = hidden and true or false
    if b then
        placeButton(db().minimapAngle or 160)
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
    print("  /hv               open or close the panel; type a question and press Enter to ask the bot")
    print("  /hv find <text>   search bundled quest help, e.g. /hv find Mankrik")
    print("  /hv minimap       restore the Grok minimap button")
    print("  /hv bot [name] show or choose the active Hermes bot")
    print("  /hv opacity <0-100> set the panel background opacity")
    print("  /hv ask <question> send a question to the selected bot")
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
    elseif cmd == "bot" then
        HV.SelectBot(rest)
        print(PREFIX .. "questions go to " .. HV.CurrentBot().name .. ". Right-click the minimap button to switch.")
    elseif cmd == "ask" then
        local msg = HV.SendQuestion(rest)
        if msg then print(PREFIX .. msg) end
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

frame:SetScript("OnEvent", function(_, event)
    if event == "PLAYER_LOGOUT" then
        snapshot("logout")
    elseif event == "PLAYER_LOGIN" then
        scheduleSnapshot("login")
        if db().layout ~= 5 then
            db().layout = 5
            db().minimapHidden = false
        end
        HV.EnableChatLog()
        makeMinimapButton()
        makePanel()
        if showBox and showBox.SetChecked then showBox:SetChecked(not db().minimapHidden) end
        print(PREFIX .. "v" .. VERSION .. " loaded. Click the Grok minimap button or type /hv. HUD: " .. HUD_HOTKEY .. ".")
    else
        scheduleSnapshot(event)
    end
end)
