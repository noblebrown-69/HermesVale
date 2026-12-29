-- Offline harness: loads the HermesVale addon with stubbed WoW APIs
local out = print
-- and exercises the minimap button, tooltip, panel, search, and slash commands.
-- Run from the repository root:  lua5.1 tests/addon_harness.lua

local ADDON = arg[1] or "addon/HermesVale"
local passed, failed = 0, 0
local function check(ok, what)
    if ok then passed = passed + 1; out("[ok]   " .. what)
    else failed = failed + 1; out("[fail] " .. what) end
end

-- ---- stub frames -----------------------------------------------------------
local Frame = {}
Frame.__index = function(t, k)
    local m = Frame[k]
    if m then return m end
    -- Unknown widget methods become no-ops that return the frame.
    return function() return nil end
end

function Frame:SetScript(name, fn) self.scripts[name] = fn end
function Frame:GetScript(name) return self.scripts[name] end
function Frame:Show() self.shown = true end
function Frame:Hide() self.shown = false end
function Frame:IsShown() return self.shown end
function Frame:RegisterEvent(e) self.events[e] = true end
function Frame:CreateTexture()
    local t = setmetatable({ shown = true, scripts = {}, events = {} }, Frame)
    return t
end
function Frame:CreateFontString()
    local fs = setmetatable({ shown = true, scripts = {}, events = {}, text = "" }, Frame)
    frames[#frames + 1] = fs
    function fs:SetText(s) self.text = s end
    function fs:GetText() return self.text end
    return fs
end
function Frame:SetPoint(...) self.points = { ... } end
function Frame:ClearAllPoints() self.points = nil end
function Frame:GetText() return self.text or "" end
function Frame:SetText(s)
    self.text = s
    if self.scripts.OnTextChanged then self.scripts.OnTextChanged(self) end
end
function Frame:GetCenter() return 100, 100 end
function Frame:GetEffectiveScale() return 1 end

frames = {}
function CreateFrame(kind, name, parent, template)
    local f = setmetatable({ kind = kind, name = name, parent = parent, template = template,
                             shown = true, scripts = {}, events = {}, text = "" }, Frame)
    if name then _G[name] = f end
    frames[#frames + 1] = f
    return f
end

Minimap = setmetatable({ shown = true, scripts = {}, events = {} }, Frame)
function Minimap:GetWidth() return 140 end
function Minimap:GetHeight() return 140 end

local sent = {}
function SendChatMessage(msg, kind, lang, target) sent[#sent + 1] = { msg = msg, kind = kind, target = target } end
local logging = false
function LoggingChat(v) if v ~= nil then logging = v and true or false end return logging end
UIParent = setmetatable({ shown = true, scripts = {}, events = {} }, Frame)
UISpecialFrames = {}

local tip = { lines = {} }
GameTooltip = tip
function tip:SetOwner(owner) self.owner = owner; self.lines = {} end
function tip:SetText(s) self.lines = { s } end
function tip:AddLine(s) self.lines[#self.lines + 1] = s end
function tip:Show() self.shown = true end
function tip:Hide() self.shown = false end

function GetCursorPosition() return 100, 180 end
function GetTime() return 0 end
function time() return 1700000000 end
function UnitName() return "Tester" end
function UnitClass() return "Warrior", "WARRIOR" end
function UnitLevel() return 20 end
function UnitFactionGroup() return "Horde" end
function GetRealmName() return "TestRealm" end
function GetZoneText() return "The Barrens" end
function GetSubZoneText() return "The Crossroads" end
function GetMoney() return 1234 end
function GetInventoryItemID() return nil end
C_Map = {
    GetBestMapForUnit = function() return 1413 end,
    GetMapInfo = function() return { name = "The Barrens" } end,
    GetPlayerMapPosition = function()
        return { GetXY = function() return 0.521, 0.308 end }
    end,
}
C_QuestLog = {
    GetNumQuestLogEntries = function() return 1 end,
    GetInfo = function() return { title = "Lost in Battle", questID = 4921, level = 20 } end,
    IsComplete = function() return false end,
    IsOnQuest = function(id) return id == 4921 end,
}
C_Timer = { After = function(_, fn) fn() end }
SlashCmdList = {}

local chat = {}

function print(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
    chat[#chat + 1] = table.concat(parts, " ")
end

-- ---- load addon ------------------------------------------------------------
HermesValeDB = nil
assert(loadfile(ADDON .. "/QuestData.lua"))()
assert(loadfile(ADDON .. "/HermesVale.lua"))()
local HV = HermesVale
check(type(HV) == "table", "addon loads and exposes HermesVale")

local events
for _, f in ipairs(frames) do
    if f.events.PLAYER_LOGIN then events = f end
end
check(events ~= nil, "event frame registers PLAYER_LOGIN")
events.scripts.OnEvent(events, "PLAYER_LOGIN")

-- ---- minimap button --------------------------------------------------------
local btn = HermesValeMinimapButton
check(btn ~= nil and btn.parent == Minimap, "minimap button is created on the Minimap")
check(btn and btn:IsShown(), "minimap button is shown by default")

btn.scripts.OnEnter(btn)
local tipText = table.concat(tip.lines, "\n")
check(tip.owner == btn, "tooltip is anchored to the minimap button")
check(tipText:find("Ctrl+Shift+H", 1, true) ~= nil, "tooltip names the HUD hotkey Ctrl+Shift+H")
check(tipText:lower():find("show or hide", 1, true) ~= nil, "tooltip says the hotkey shows or hides the HUD")
check(tipText:find("--watch-wow", 1, true) ~= nil, "tooltip says how to start the HUD (--watch-wow)")
check(tipText:find("Left%-click") ~= nil, "tooltip explains left-click opens the panel")
out("---- tooltip ----\n" .. tipText:gsub("|c%x%x%x%x%x%x%x%x", ""):gsub("|r", "") .. "\n-----------------")

local panel = HermesValePanel
check(panel ~= nil and not panel:IsShown(), "panel exists and starts hidden")
btn.scripts.OnClick(btn, "LeftButton")
check(panel:IsShown(), "left-click on the minimap button opens the panel")
btn.scripts.OnClick(btn, "LeftButton")
check(not panel:IsShown(), "second left-click closes the panel")

-- drag around the minimap: cursor above the minimap center -> angle 90
btn.scripts.OnDragStart(btn)
check(btn.scripts.OnUpdate ~= nil, "drag starts tracking the cursor")
btn.scripts.OnUpdate(btn)
btn.scripts.OnDragStop(btn)
check(btn.scripts.OnUpdate == nil, "drag stops tracking the cursor")
check(HermesValeDB.minimapAngle and math.abs(HermesValeDB.minimapAngle - 90) < 0.01,
      "drag stores the new minimap angle (got " .. tostring(HermesValeDB.minimapAngle) .. ")")

btn.scripts.OnClick(btn, "RightButton")
check(btn:IsShown() and not HermesValeDB.minimapHidden, "right-click never hides the minimap button")
check(HV.CurrentBot().id == "demo", "right-click cycles the bot (Igrushka -> Demo)")
btn.scripts.OnClick(btn, "RightButton")
check(btn:IsShown() and HV.CurrentBot().id == "igrushka", "right-click cycles back to Igrushka and keeps the button shown")

-- edge placement: center on the ring, width/2 + 8 = 78 for a 140 px minimap
local pt = btn.points
local px, py = pt and pt[4] or 0, pt and pt[5] or 0
check(math.abs(math.sqrt(px * px + py * py) - 78) < 0.01,
      "minimap button center sits on the minimap edge (radius " .. string.format("%.1f", math.sqrt(px * px + py * py)) .. ")")
check(math.abs(HermesValeDB.minimapAngle - 90) < 0.01, "drag keeps the saved angle")

-- ---- slash commands --------------------------------------------------------
check(SLASH_HERMESVALE1 == "/hv" and SLASH_HERMESVALE2 == "/hermesvale", "/hv and /hermesvale are registered")
local slash = SlashCmdList.HERMESVALE
-- hide only through the settings checkbox, then /hv minimap always restores
local showBox = HermesValeShowMinimap
check(showBox ~= nil, "panel has a show-minimap checkbox")
showBox.scripts.OnClick(showBox)
check(not btn:IsShown() and HermesValeDB.minimapHidden == true, "unchecking the settings checkbox hides the minimap button")
slash("minimap")
check(btn:IsShown() and HermesValeDB.minimapHidden == false, "/hv minimap restores the hidden button")
btn:Hide()
slash("minimap")
check(btn:IsShown(), "/hv minimap restores a button that is hidden even when the saved flag says shown")
pt = btn.points
check(pt and math.abs(math.sqrt(pt[4] ^ 2 + pt[5] ^ 2) - 78) < 0.01, "/hv minimap puts the button back on the edge")

-- chat-log bridge
check(logging == true, "login turns on chat logging")
local box = HermesValeSearch
box:SetText("Is this working?")
box.scripts.OnEnterPressed(box)
check(#sent == 1 and sent[1].kind == "WHISPER" and sent[1].msg == "[HV:igrushka] Is this working?",
      "Enter in the panel whispers a tagged question (got " .. tostring(sent[1] and sent[1].msg) .. ")")
check(sent[1] and sent[1].target == "Tester-TestRealm", "the tagged whisper goes to the player's own character")
local sentStatus = false
for _, f in ipairs(frames) do
    if (f.text or ""):find("Sent to Igrushka, answer on your HUD", 1, true) then sentStatus = true end
end
check(sentStatus, "panel says 'Sent to Igrushka, answer on your HUD'")
btn.scripts.OnClick(btn, "RightButton")
box:SetText("And now?")
box.scripts.OnEnterPressed(box)
check(sent[2] and sent[2].msg == "[HV:demo] And now?", "the selected bot is named in the tag")
btn.scripts.OnClick(btn, "RightButton")

-- opacity
check(HV.Opacity() == 30, "panel background defaults to 30% opacity")
slash("opacity 45")
check(HermesValeDB.opacity == 45, "/hv opacity 45 is saved")
slash("opacity 250")
check(HermesValeDB.opacity == 100, "/hv opacity clamps to 100")
slash("opacity 30")
slash("")
check(panel:IsShown(), "/hv opens the panel")
slash("")
check(not panel:IsShown(), "/hv closes the panel")

-- ---- search ----------------------------------------------------------------
local results, total = HV.Search("Mankrik")
check(total >= 2, "search 'Mankrik' finds the giver and the objective (total " .. total .. ")")
local sawGiver, sawWife = false, false
for _, e in ipairs(results) do
    if e.npc == "Mankrik" and e.role == "giver" then sawGiver = true end
    if e.npc:find("wife") and e.role == "objective" then sawWife = true end
end
check(sawGiver, "search 'Mankrik' returns Mankrik as quest giver")
check(sawWife, "search 'Mankrik' returns Mankrik's wife objective")

results = HV.Search("where's Mankrik's wife?")
check(#results >= 1 and results[1].quest == "Lost in Battle", "natural question \"where's Mankrik's wife?\" matches Lost in Battle")

results, total = HV.Search("mankrik silithus")
check(total == 0, "all query words must match (mankrik + silithus -> 0)")

results, total = HV.Search("")
check(total == 0, "empty query returns nothing")

local head, where = HV.FormatResult(results and HV.Search("Mankrik")[1])
check(where:find("The Barrens", 1, true) and where:find("%d+%.%d, %d+%.%d"), "result line shows zone and coordinates")
check(where:find("in your quest log", 1, true) ~= nil, "result line shows quest-log status")
out("---- result ----\n" .. (head .. "\n" .. where):gsub("|c%x%x%x%x%x%x%x%x", ""):gsub("|r", "") .. "\n----------------")

-- data hygiene: every entry has the documented fields and a source
local wellFormed = true
for _, e in ipairs(HermesValeQuestData) do
    if type(e.quest) ~= "string" or type(e.npc) ~= "string" or type(e.zone) ~= "string" or
       type(e.x) ~= "number" or type(e.y) ~= "number" or type(e.source) ~= "string" or
       e.x < 0 or e.x > 100 or e.y < 0 or e.y > 100 then
        wellFormed = false
    end
end
check(wellFormed and #HermesValeQuestData >= 4, "every data entry has quest, npc, zone, x/y in 0-100, and a source")

-- ---- panel search box and hint ---------------------------------------------
slash("find Mankrik")
check(panel:IsShown(), "/hv find Mankrik opens the panel")
local shownRows = 0
for _, f in ipairs(frames) do
    if type(f.head) == "table" and f:IsShown() and f.head:GetText() ~= "" then shownRows = shownRows + 1 end
end
check(shownRows >= 2, "panel shows result rows for Mankrik (" .. shownRows .. ")")
local hintFound, statusFound = false, false
for _, f in ipairs(frames) do
    local t = f.text or ""
    if t:find("answer shows on the desktop HUD", 1, true) and t:find("Ctrl+Shift+H", 1, true) then hintFound = true end
    if t:find("match", 1, true) and t:find("You are in The Barrens", 1, true) then statusFound = true end
end
check(hintFound, "panel shows the HUD hotkey hint")
check(statusFound, "panel status line shows match count and player location")

local box = HermesValeSearch
box:SetText("Gazrog")
local gaz = false
for _, f in ipairs(frames) do
    if type(f.head) == "table" and f:IsShown() and (f.head:GetText()):find("Raptor Thieves", 1, true) then gaz = true end
end
check(gaz, "typing in the search box updates results (Gazrog -> Raptor Thieves)")

slash("help")
local helpHotkey = false
for _, line in ipairs(chat) do
    if line:find("Ctrl+Shift+H", 1, true) then helpHotkey = true end
end
check(helpHotkey, "/hv help mentions the HUD hotkey")

-- snapshot still recorded
check(HermesValeDB.character and HermesValeDB.character.name == "Tester", "snapshot still records the character")
check(HermesValeDB.minimapAngle ~= nil, "snapshot keeps minimap settings")

-- ---- missing optional APIs (defensive feature detection) -------------------
C_Map, C_QuestLog, C_Timer, GameTooltip = nil, nil, nil, nil
btn.scripts.OnEnter(btn)  -- must not error without GameTooltip
local ok = pcall(function() slash("find Mankrik") end)
check(ok, "search still works when C_Map, C_QuestLog, and GameTooltip are missing")


-- Custom bot list synced from config.ini + arbitrary /hv bot <name>
HV.SetBots({
    { id = "guide", name = "GuideBot" },
    { id = "scout", name = "Scout" },
})
check(HV.CurrentBot().id == "guide" and HV.CurrentBot().name == "GuideBot",
      "SetBots switches addon bot list to config.ini bots")
HV.CycleBot()
check(HV.CurrentBot().id == "scout", "CycleBot cycles through custom bot list")
HV.SelectBot("CustomBot")
check(HV.CurrentBot().id == "custombot" and HV.CurrentBot().name == "CustomBot",
      "SelectBot accepts any custom bot name dynamically")
HV.SetBots(nil)
check(HV.CurrentBot().id == "igrushka", "SetBots(nil) restores default bot list")

out(passed .. "/" .. (passed + failed) .. " harness checks passed")
os.exit(failed == 0 and 0 or 1)
