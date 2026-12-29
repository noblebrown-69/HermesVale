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
    t.parentFrame = self
    frames[#frames + 1] = t
    return t
end
function Frame:SetColorTexture(r, g, b, a) self.rgba = { r, g, b, a } end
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
function Frame:SetSize(w, h) self.w, self.h = w, h end
function Frame:SetWidth(w) self.w = w end
function Frame:SetHeight(h) self.h = h end
function Frame:GetWidth() return self.w end
function Frame:GetHeight() return self.h end
function Frame:GetLeft() return self.left or 120 end
function Frame:GetTop() return self.top or 600 end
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
local logCalls = {}
function LoggingChat(v)
    if v ~= nil then
        logging = v and true or false
        logCalls[#logCalls + 1] = logging
    end
    return logging
end
local joinedChannels = {}
local removedChannels = {}
NUM_CHAT_WINDOWS = 2
ChatFrame1 = { name = "ChatFrame1" }
ChatFrame2 = { name = "ChatFrame2" }
function JoinChannelByName(name, pass)
    if not joinedChannels[name] then
        local idx = 5
        for _ in pairs(joinedChannels) do idx = idx + 1 end
        joinedChannels[name] = { idx = idx, pass = pass }
    end
end
function GetChannelName(name)
    local c = joinedChannels[name]
    if c then return c.idx, name end
    return 0, nil
end
function ChatFrame_RemoveChannel(cf, name)
    removedChannels[#removedChannels + 1] = { cf = cf.name, chan = name }
end
local reloadCount = 0
function ReloadUI() reloadCount = reloadCount + 1 end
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
function UnitRace() return "Tauren", "Tauren" end
function UnitSex() return 2 end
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
assert(loadfile(ADDON .. "/Answers.lua"))()
assert(loadfile(ADDON .. "/HermesVale.lua"))()
local HV = HermesVale
check(type(HV) == "table", "addon loads and exposes HermesVale")

local events
for _, f in ipairs(frames) do
    if f.events.PLAYER_LOGIN then events = f end
end
check(events ~= nil, "event frame registers PLAYER_LOGIN")
events.scripts.OnEvent(events, "PLAYER_LOGIN")
for _ = 1, 6 do events.scripts.OnUpdate(events, 0.5) end   -- let the login level frame pass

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

-- asking from the panel: paints the question into the pixel strip; no chat at all
local function stripCells()
    local strip = HermesValePixelStrip
    if not strip or not strip:IsShown() then return nil end
    local cells = {}
    for _, f in ipairs(frames) do
        if f.parentFrame == strip and f.shown and f.rgba and f.points then
            local x, y = f.points[4] or 0, -(f.points[5] or 0)
            local c = (f.rgba[1] >= 0.5 and 4 or 0) + (f.rgba[2] >= 0.5 and 2 or 0) + (f.rgba[3] >= 0.5 and 1 or 0)
            cells[#cells + 1] = { x = x, y = y, c = c }
        end
    end
    table.sort(cells, function(p, q) if math.abs(p.y - q.y) > 0.5 then return p.y < q.y end return p.x < q.x end)
    local out = {}
    for _, c in ipairs(cells) do out[#out + 1] = c.c end
    return out
end

-- Decodes strip cells back to a frame: returns type, seq, bot, payload string.
local function decodeStrip()
    local cells = stripCells()
    if not cells or #cells < 8 then return nil end
    for i = 1, 4 do if cells[i] ~= 7 or cells[i + 4] ~= 0 then return nil end end
    local bytes, acc, bits = {}, 0, 0
    for i = 9, #cells do
        acc = acc * 8 + cells[i]
        bits = bits + 3
        while bits >= 8 do
            bits = bits - 8
            local div = 2 ^ bits
            bytes[#bytes + 1] = math.floor(acc / div) % 256
            acc = acc % div
        end
    end
    if #bytes < 11 or bytes[1] ~= 0xB6 or bytes[2] ~= 0x47 then return nil end
    local len = bytes[9]
    local payload = {}
    for i = 1, len do payload[#payload + 1] = string.char(bytes[9 + i]) end
    return { kind = bytes[4], seq = bytes[5], bot = bytes[6], page = bytes[7], pages = bytes[8], payload = table.concat(payload) }
end

local evFrame
for _, f in ipairs(frames) do if f.scripts.OnUpdate and f.events and f.events.PLAYER_LOGIN then evFrame = f end end
check(evFrame ~= nil, "pixel: event frame drives the strip with OnUpdate")
local function tick(sec) if evFrame then evFrame.scripts.OnUpdate(evFrame, sec) end end

check(HermesValeGetAnswerButton == nil, "Get answer button is gone")
check(stripCells() == nil, "pixel: strip is hidden when nothing is queued")

local box = HermesValeSearch
box:SetText("Is this working?")
box.scripts.OnEnterPressed(box)
tick(0.01)
local st = HermesValePixelStrip
local n = 0
for _, f in ipairs(frames) do if st and f.parentFrame == st then n = n + 1 end end
local d = decodeStrip()
check(d ~= nil and d.kind == 1, "pixel: Enter paints a question frame in the strip (type 1)")
check(d ~= nil and d.payload:sub(9) == "Is this working?", "pixel: question text round-trips through the cells")
check(d ~= nil and d.bot == 1, "pixel: bot index 1 is the first bot (got " .. tostring(d and d.bot) .. ")")
check(#sent == 0, "pixel: sending a question sends no chat")
local seq1 = d and d.seq
check(HV.HasPending() and #HV.PendingQuestions() == 1, "pending question is saved in SavedVariables")

-- golden vector: fixed frame -> fixed cells, shared with the C++ decoder test
local rect = string.char(0x04, 0x67, 0x09, 0xc4, 0x0d, 0xec, 0x0c, 0xa3)
local golden = HV.PixelCells(HV.PixelFrame(1, 7, 2, 0, 1, rect .. "Where is Mankrik's wife?"))
local gf = io.open("tests/pixel_golden_cells.txt", "w")
gf:write(table.concat(golden, " "), "\n")
gf:close()
check(#golden == 123 and golden[1] == 7 and golden[5] == 0, "pixel: golden vector has the 4-white/4-black preamble")

-- pages advance and the strip clears after the queue drains
for _ = 1, 40 do tick(0.5) end
check(stripCells() == nil, "pixel: strip clears after the message has been shown")

-- Switching bots routes to the new bot
btn.scripts.OnClick(btn, "RightButton")
box:SetText("And now?")
box.scripts.OnEnterPressed(box)
tick(0.01)
d = decodeStrip()
check(d ~= nil and d.kind == 1 and d.bot == 2 and d.payload:sub(9) == "And now?",
      "after switching bots Enter paints the new bot index")
check(d ~= nil and d.seq ~= seq1, "pixel: each message gets a new sequence number")
check(panel.hint and panel.hint:GetText():find("Demo / Offline", 1, true) ~= nil, "footer hint follows the selected bot")
btn.scripts.OnClick(btn, "RightButton")
for _ = 1, 40 do tick(0.5) end
slash("ask hello there")
tick(0.01)
d = decodeStrip()
check(d ~= nil and d.kind == 1 and d.bot == 1 and d.payload:sub(9) == "hello there",
      "/hv ask paints a question frame")
check(#sent == 0, "/hv ask sends no chat")
for _ = 1, 40 do tick(0.5) end
HermesValeDB.pending = {}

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
    local t = type(f.text) == "string" and f.text or ""
    if t:find("Ctrl+Shift+H", 1, true) and t:find("over this panel", 1, true) then hintFound = true end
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
check(HermesValeDB.character and HermesValeDB.character.race == "Tauren" and HermesValeDB.character.raceFile == "Tauren"
    and HermesValeDB.character.sex == "male", "snapshot records race and sex")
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


-- ---- footer layout: no overlaps at any panel size ---------------------------
local function overlaps(a, b)
    return a.x < b.x + b.w and b.x < a.x + a.w and a.y < b.y + b.h and b.y < a.y + a.h
end
local sizes = { {380, 330}, {320, 250}, {800, 760}, {320, 760}, {800, 250}, {500, 400} }
local clean, inside = true, true
for _, sz in ipairs(sizes) do
    for _, hs in ipairs({ {12, 12}, {36, 24}, {60, 48} }) do
        local L = HV.FooterLayout(sz[1], sz[2], hs[1], hs[2])
        local parts = { L.status, L.hint, L.check, L.label, L.slider, L.grip }
        for i = 1, #parts do
            for j = i + 1, #parts do
                if overlaps(parts[i], parts[j]) then clean = false end
            end
            local r = parts[i]
            if r.x < 0 or r.y < 0 or r.x + r.w > L.width + 0.01 or r.y + r.h > L.height then inside = false end
        end
        if L.status.w ~= L.width - 28 or L.hint.w ~= L.width - 28 then inside = false end
    end
end
check(clean, "footer: status, hint, checkbox, label, slider, and grip never overlap (6 sizes x 3 wrap heights)")
local Lp = HV.FooterLayout(380, 330, 24, 24, true)
check(Lp.getBtn ~= nil and Lp.getBtn.y >= Lp.status.y + Lp.status.h and Lp.footerTop >= Lp.getBtn.y + Lp.getBtn.h,
      "footer: Get answer button sits cleanly above status without overlapping")
check(inside, "footer: every part stays inside the panel and text spans the panel width")
local small = HV.FooterLayout(320, 250, 48, 36)
local tall = HV.FooterLayout(380, 760, 12, 12)
check(small.rows < tall.rows and tall.rows == 12, "footer: taller panels show more result rows (" .. small.rows .. " vs " .. tall.rows .. ")")
check(small.footerTop > HV.FooterLayout(320, 250, 12, 12).footerTop, "footer: wrapped status and hint reserve more height")

-- ---- resize clamping and saving ---------------------------------------------
local w, h = HV.ClampPanelSize(100, 100)
check(w == 320 and h == 250, "resize clamps to the minimum 320x250 (got " .. w .. "x" .. h .. ")")
w, h = HV.ClampPanelSize(5000, 5000)
check(w == 800 and h == 760, "resize clamps to the maximum 800x760 (got " .. w .. "x" .. h .. ")")
w, h = HV.ClampPanelSize(nil, nil)
check(w == 380 and h == 330, "missing size falls back to the default 380x330")
w, h = HV.ClampPanelSize(450.4, 399.6)
check(w == 450 and h == 400, "resize keeps in-range sizes, rounded")

local grip = HermesValeResizeGrip
check(grip ~= nil and grip.scripts.OnMouseDown and grip.scripts.OnMouseUp, "panel has a bottom-right resize grip")
check(panel:GetWidth() == 380 and panel:GetHeight() == 330, "panel starts at 380x330")
grip.scripts.OnMouseDown(grip, "LeftButton")
panel:SetSize(520, 480)
panel.left, panel.top = 200, 650
grip.scripts.OnMouseUp(grip, "LeftButton")
check(HermesValeDB.panelW == 520 and HermesValeDB.panelH == 480,
      "resize saves the panel size in SavedVariables (got " .. tostring(HermesValeDB.panelW) .. "x" .. tostring(HermesValeDB.panelH) .. ")")
check(HermesValeDB.panelLeft == 200 and HermesValeDB.panelTop == 650, "resize saves the panel position")
check(panel.layout and panel.layout.width == 520 and panel.layout.rowW == 492, "results reflow to the new width")
grip.scripts.OnMouseDown(grip, "LeftButton")
panel:SetSize(2000, 50)
grip.scripts.OnMouseUp(grip, "LeftButton")
check(panel:GetWidth() == 800 and panel:GetHeight() == 250 and HermesValeDB.panelW == 800 and HermesValeDB.panelH == 250,
      "resize past the limits is clamped and the clamped size is saved")
panel:SetSize(520, 480)
panel.scripts.OnDragStop(panel)
check(HermesValeDB.panelW == 520 and HermesValeDB.panelH == 480, "moving the panel saves size and position too")

HermesValeDB.panelW, HermesValeDB.panelH = 600, 500
local restoredW, restoredH = HV.ClampPanelSize(HermesValeDB.panelW, HermesValeDB.panelH)
check(restoredW == 600 and restoredH == 500, "saved size is what the next login restores")
local badW, badH = HV.ClampPanelSize("wide", -5)
check(badW == 380 and badH == 250, "corrupt saved size is clamped or defaulted (got " .. badW .. "x" .. badH .. ")")


-- ---- docked mode: normalized rect, wire encoding, open/close markers, /hv dock
GetScreenWidth = function() return 1920 end
GetScreenHeight = function() return 1080 end
UIParent.GetEffectiveScale = function() return 1.0 end
panel.GetEffectiveScale = function() return 1.0 end
panel.left, panel.top = 100, 900
panel:SetSize(400, 360)

local nx, ny, nw, nh = HV.ResultsRectNormalized(panel)
check(nx ~= nil and math.abs(nx - (114 / 1920)) < 0.001 and
      math.abs(ny - (1.0 - (830 / 1080))) < 0.001 and
      math.abs(nw - (372 / 1920)) < 0.001 and nh > 0.10,
      "dock: normalizes panel results rect into [0,1] top-left screen coords")

local enc = HV.EncodeResultsRect(panel)
check(enc:match("^@%d+,%d+,%d+,%d+$") ~= nil, "dock: encodes normalized rect as @x,y,w,h (" .. enc .. ")")

-- Scale independence: half UI scale with doubled screen units gives identical normalized rect
GetScreenWidth = function() return 3840 end
GetScreenHeight = function() return 2160 end
UIParent.GetEffectiveScale = function() return 0.5 end
panel.GetEffectiveScale = function() return 0.5 end
panel.left, panel.top = 200, 1800
panel:SetSize(800, 720)
local nx2, ny2, nw2 = HV.ResultsRectNormalized(panel)
check(math.abs(nx2 - (214 / 3840)) < 0.001 and math.abs(nw2 - (772 / 3840)) < 0.001,
      "dock: accounts for panel and UIParent effective scale")

-- Reset to 1920x1080 scale 1
GetScreenWidth = function() return 1920 end
GetScreenHeight = function() return 1080 end
UIParent.GetEffectiveScale = function() return 1.0 end
panel.GetEffectiveScale = function() return 1.0 end
panel.left, panel.top = 100, 900
panel:SetSize(400, 360)

HV.SendQuestion("Where is Mankrik?")
tick(0.01)
d = decodeStrip()
local rectOk = false
if d and d.kind == 1 then
    local x = d.payload:byte(1) * 256 + d.payload:byte(2)
    rectOk = x > 0 and x < 10000 and d.payload:sub(9) == "Where is Mankrik?"
end
check(rectOk, "dock: question frame carries the panel results rect")

-- Dragging / resizing does NOT emit chat spam
panel.left, panel.top = 250, 820
panel.scripts.OnDragStop(panel)
check(#sent == 0, "dock: moving panel sends no chat")

-- Panel hide/show emits panel=close / panel=open markers
for _ = 1, 40 do tick(0.5) end
if panel.scripts.OnHide then panel.scripts.OnHide(panel) end
tick(0.01)
d = decodeStrip()
check(d ~= nil and d.kind == 3, "dock: hiding panel paints a panel-close frame")
for _ = 1, 40 do tick(0.5) end
if panel.scripts.OnShow then panel.scripts.OnShow(panel) end
tick(0.01)
d = decodeStrip()
check(d ~= nil and d.kind == 2 and #d.payload == 8, "dock: showing panel paints a panel-open frame with rect")

-- /hv dock off, on, nudge
for _ = 1, 40 do tick(0.5) end
SlashCmdList.HERMESVALE("dock off")
tick(0.01)
d = decodeStrip()
check(not HV.DockEnabled() and d ~= nil and d.kind == 5, "dock: /hv dock off disables dock and notifies HUD")
for _ = 1, 40 do tick(0.5) end
SlashCmdList.HERMESVALE("dock on")
tick(0.01)
d = decodeStrip()
check(HV.DockEnabled() and d ~= nil and d.kind == 4, "dock: /hv dock on enables dock and notifies HUD")
for _ = 1, 40 do tick(0.5) end
SlashCmdList.HERMESVALE("dock nudge -10 14")
tick(0.01)
d = decodeStrip()
local ox, oy = HV.DockOffset()
check(ox == -10 and oy == 14 and d ~= nil and d.kind == 6 and d.payload == string.char(0xff, 0xf6, 0x00, 0x0e),
      "dock: /hv dock nudge saves offset and paints i16 nudge")
check(#sent == 0, "dock: no chat messages were sent at all")

-- ---- v0.4: auto combat log, objectives, XP, live state ----------------------
local logging, logs = false, {}
function LoggingCombat(...)
    if select("#", ...) > 0 then logging = (...) logs[#logs + 1] = logging end
    return logging
end
HV.StartCombatLog()
check(logging and chat[#chat]:find("combat logging on"), "log: starts combat logging with a one-line notice")
local n = #logs
HV.StartCombatLog()
check(#logs == n, "log: leaves running combat logging alone")
SlashCmdList.HERMESVALE("log")
check(HermesValeDB.autoLog == false and not logging and not HV.StartCombatLog(), "log: /hv log toggles off and saves the choice")
SlashCmdList.HERMESVALE("log on")
check(HermesValeDB.autoLog == true and logging, "log: /hv log on resumes")

local clock, xp = 1700000000, 1000
function time() return clock end
function UnitXP() return xp end
function UnitXPMax() return 20000 end
function GetQuestLogCompletionText() return "Return to Sergra Darkthorn." end
C_QuestLog = {
    GetNumQuestLogEntries = function() return 1 end,
    GetInfo = function() return { title = "Disrupt the Attacks", questID = 871, level = 12 } end,
    IsComplete = function() return false end,
    GetQuestObjectives = function() return { { text = "Razormane Thornweaver slain: 5/8", type = "monster", numFulfilled = 5, numRequired = 8, finished = false } } end,
}
issecretvalue = function(v) return v == "<secret>" end
HV.TrackXP()
clock, xp = clock + 120, xp + 400
events.scripts.OnEvent(events, "PLAYER_XP_UPDATE")
local row = HermesValeDB.xpLedger.Tester["The Barrens"]
check(row and row.xp == 400 and row.secs == 120, "xp: ledger records XP and seconds per zone")
SlashCmdList.HERMESVALE("snapshot")
local q = HermesValeDB.quests[1]
check(q.objectives and q.objectives[1].have == 5 and q.turnIn == "Return to Sergra Darkthorn." and HermesValeDB.character.xp == 1400, "snapshot: objectives, turn-in text and XP")
for _ = 1, 40 do tick(0.5) end
SlashCmdList.HERMESVALE("debrief")
tick(0.01)
local live = decodeStrip()
check(live and live.kind == 7 and live.payload:find("Q|871|0|5", 1, true), "live state: frame precedes an in-game question")
check(live and live.payload:find("Q|871|0|5|Disrupt the Attacks|monster|8|Razormane Thornweaver slain: 5/8|1", 1, true), "live state: quests known at load carry their objective text")
check(not HV.SendLiveState(), "live state: unchanged state is not resent")
local asked
for _ = 1, 6 do tick(0.5) local f = decodeStrip() if f and f.kind == 1 then asked = f.payload:sub(9) end end
check(asked == "/debrief", "debrief: /hv debrief is forwarded to the HUD")
for _ = 1, 40 do tick(0.5) end
C_QuestLog.GetNumQuestLogEntries = function() return 6 end
C_QuestLog.GetInfo = function(i) return { title = "A Fairly Long Quest Title " .. i, questID = 900 + i, level = 12 } end
C_QuestLog.GetQuestObjectives = function() return {
    { text = "2/8 Razormane Thornweaver slain", type = "monster", numFulfilled = 2, numRequired = 8 },
    { text = "1/4 Razormane Hunter slain", type = "monster", numFulfilled = 1, numRequired = 4 } } end
local many = HV.LiveStatePayload() or ""
check(many:find("O|901|2|monster|4|1/4 Razormane Hunter slain", 1, true) and #many <= 540, "live state: every objective is described within three pages")
local rest = HV.LiveStatePayload() or ""
check(rest:find("Q|906|", 1, true) and not rest:find("Q|901|", 1, true), "live state: quests that did not fit follow next time")
for _ = 1, 40 do tick(0.5) end
events.scripts.OnEvent(events, "PLAYER_LEVEL_UP", 21)   -- UnitLevel still says 20
tick(0.01)
local up = decodeStrip()
check(events.events.PLAYER_LEVEL_UP and up and up.kind == 7 and up.payload == "S|Tester|21|0|0|", "level: PLAYER_LEVEL_UP is sent to the HUD at once")
check(HermesValeDB.character.level == 21, "level: the level-up event beats a lagging UnitLevel")
events.scripts.OnEvent(events, "PLAYER_LOGOUT")
check(HermesValeDB.character.level == 21, "level: a stale UnitLevel at logout keeps the reached level")
function UnitXP() return "<secret>" end
check(HV.TrackXP() == nil, "xp: secret values are ignored")
issecretvalue = nil
out(passed .. "/" .. (passed + failed) .. " harness checks passed")
os.exit(failed == 0 and 0 or 1)
