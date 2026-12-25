-- Blox Fruits Banana Hub with Aurion quest-UI shim.
-- Execute this file (or put it in autoexec), then enable Auto Farm Level in the hub.
-- Re-run after every place teleport: PlayerGui is recreated and the hub state dies with the old DataModel.
local function __aurionInstallQuestShim()
-- Blox Fruits quest UI shim for Banana Hub (and similar hubs).
--
-- Current Blox Fruits clients render the active quest under
-- PlayerGui.HUDRoot.Root.HUD.CoreSafeArea.QuestWindow, but Banana Hub's
-- quest detection reads the legacy paths PlayerGui.Main.Quest and
-- PlayerGui.TrackedQuestFrame, which no longer exist. The autofarm loop
-- therefore never sees the taken quest, never targets the mobs, and sits
-- at the quest NPC re-issuing StartQuest forever (works on no executor
-- with the current game UI; the hub was written against the old paths).
--
-- This shim recreates those legacy objects in PlayerGui and mirrors the
-- real QuestWindow's visibility/title into them a few times per second.
-- Run it BEFORE loading the hub. It is idempotent and client-local only:
-- it creates only missing instances and never touches existing game GUI.

local Players = game:GetService("Players")
local player = Players.LocalPlayer
while not player do
    task.wait()
    player = Players.LocalPlayer
end

local pg = player.PlayerGui
if pg:FindFirstChild("__aurion_quest_shim") then
    return
end

local function findQuestWindow()
    local cur = pg:FindFirstChild("HUDRoot")
    for _, name in ipairs({ "Root", "HUD", "CoreSafeArea", "QuestWindow" }) do
        if not cur then
            return nil
        end
        cur = cur:FindFirstChild(name)
    end
    return cur
end

local function findTitle(qw)
    if not qw then
        return nil
    end
    local direct = qw:FindFirstChild("Title_1")
    if direct and direct:IsA("TextLabel") then
        return direct
    end
    for _, d in ipairs(qw:GetDescendants()) do
        if d:IsA("TextLabel") and (d.Text:find("Defeat") or d.Text:find("%(%d+/%d+%)")) then
            return d
        end
    end
    return nil
end

local function ensureChild(parent, className, name)
    local child = parent:FindFirstChild(name)
    if child then
        return child
    end
    child = Instance.new(className)
    child.Name = name
    child.Parent = parent
    return child
end

-- Marker so re-running the shim is a no-op (checked above via pg).
local marker = Instance.new("Frame")
marker.Name = "__aurion_quest_shim"
marker.Visible = false
marker.Parent = pg

-- Legacy Main.Quest hierarchy: Quest > Container > QuestTitle > Title
local main = pg:FindFirstChild("Main")
if not main then
    main = Instance.new("ScreenGui")
    main.Name = "Main"
    main.Parent = pg
end
local quest = ensureChild(main, "Frame", "Quest")
quest.Visible = false
local container = ensureChild(quest, "Frame", "Container")
local questTitle = ensureChild(container, "Frame", "QuestTitle")
local titleLabel = ensureChild(questTitle, "TextLabel", "Title")

-- Legacy TrackedQuestFrame: ScreenGui > Frame > header > textLabel
local tracked = pg:FindFirstChild("TrackedQuestFrame")
if not tracked then
    tracked = Instance.new("ScreenGui")
    tracked.Name = "TrackedQuestFrame"
    tracked.Parent = pg
end
tracked.Enabled = false
local trackedFrame = ensureChild(tracked, "Frame", "Frame")
trackedFrame.Visible = false
local header = ensureChild(trackedFrame, "Frame", "header")
local headerText = ensureChild(header, "TextLabel", "textLabel")

task.spawn(function()
    while true do
        local qw = findQuestWindow()
        local vis = false
        local titleText = ""
        if qw then
            vis = qw.Visible == true
            local t = findTitle(qw)
            if t then
                titleText = t.Text
            end
        end
        quest.Visible = vis
        titleLabel.Text = titleText
        tracked.Enabled = vis
        trackedFrame.Visible = vis
        headerText.Text = titleText
        task.wait(0.1)
    end
end)

print("[Aurion] Blox Fruits quest UI shim installed")

end
__aurionInstallQuestShim()

loadstring(game:HttpGet('https://api.rubis.app/v2/scrap/0jRLRAtQTkd8ZvPY/raw'))()
