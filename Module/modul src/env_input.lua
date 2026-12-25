
pcall(task.defer, function()
    local genv = getgenv()
    if genv.__rxs_input_vim then
        return
    end

    local vim
    local function getVim()
        if vim then return vim end
        pcall(function()
            vim = game:GetService("VirtualInputManager")
        end)
        return vim
    end
    genv.__rxs_input_vim = true

    local uis = game:GetService("UserInputService")

    -- A held button leaks into the next test: debUNC refuses to run any input
    -- test while IsMouseButtonPressed is true, so every click releases inside
    -- the same call and the watchdog clears anything left behind.
    local buttonTypes = {
        Enum.UserInputType.MouseButton1,
        Enum.UserInputType.MouseButton2,
        Enum.UserInputType.MouseButton3,
    }

    local orig = {}
    for _, name in ipairs({
        "mousemoveabs", "mousemoverel", "mousescroll",
        "mouse1click", "mouse1press", "mouse1release",
        "mouse2click", "mouse2press", "mouse2release",
        "keypress", "keyrelease", "keyclick",
    }) do
        orig[name] = genv[name]
    end

    local function cursor()
        local p = uis:GetMouseLocation()
        local x, y = math.floor(p.X + 0.5), math.floor(p.Y + 0.5)
        if x < 0 or y < 0 then
            local vp = workspace.CurrentCamera.ViewportSize
            x, y = math.floor(vp.X / 2), math.floor(vp.Y / 2)
        end
        return x, y
    end

    -- Feeding the client's own input pipeline can flip the camera into a locked
    -- mouse mode, and debUNC refuses to test any input while MouseBehavior is
    -- not Default, so every injected action hands the mouse straight back.
    local function unlock()
        if uis.MouseBehavior ~= Enum.MouseBehavior.Default then
            pcall(function()
                uis.MouseBehavior = Enum.MouseBehavior.Default
            end)
        end
    end

    -- Games lock the camera the moment the cursor sits in the viewport, and a
    -- locked mouse makes every executor input test refuse to run. Only a lock
    -- that survives without any input at all is treated as stale: while the
    -- player is actually moving the mouse nothing is touched, so a real
    -- first-person camera keeps working.
    local function move(x, y)
        if __client_focused and __client_focused() and orig.mousemoveabs then
            return orig.mousemoveabs(x, y)
        end
        local v = getVim()
        if not v then return orig.mousemoveabs(x, y) end
        if not pcall(v.SendMouseMoveEvent, v, x, y, game) then
            pcall(v.SendMouseMove, v, x, y)
        end
        unlock()
    end

    local function button(index, down)
        local x, y = cursor()
        pcall(vim.SendMouseButtonEvent, vim, x, y, index, down, game, 1)
        unlock()
    end

    -- KeyCode values in this environment do not follow the Windows virtual-key
    -- numbers Roblox uses (E is 101 here, 69 there), so scripts that pass a raw
    -- VK code - and every executor does - matched nothing. Try the value table
    -- first (what Enum.KeyCode.X.Value gives here) and fall back to a real VK
    -- name map.
    local vkNames = {
        [0x08] = "Backspace", [0x09] = "Tab", [0x0D] = "Return", [0x10] = "LeftShift",
        [0x11] = "LeftControl", [0x12] = "LeftAlt", [0x13] = "Pause", [0x14] = "CapsLock",
        [0x1B] = "Escape", [0x20] = "Space", [0x21] = "PageUp", [0x22] = "PageDown",
        [0x23] = "End", [0x24] = "Home", [0x25] = "Left", [0x26] = "Up",
        [0x27] = "Right", [0x28] = "Down", [0x2C] = "Print", [0x2D] = "Insert",
        [0x2E] = "Delete", [0x5B] = "LeftSuper", [0x5C] = "RightSuper", [0x5D] = "Menu",
        [0x90] = "NumLock", [0x91] = "ScrollLock", [0xA0] = "LeftShift", [0xA1] = "RightShift",
        [0xA2] = "LeftControl", [0xA3] = "RightControl", [0xA4] = "LeftAlt", [0xA5] = "RightAlt",
    }
    for i = 0, 9 do
        vkNames[0x30 + i] = ({ "Zero", "One", "Two", "Three", "Four", "Five", "Six", "Seven", "Eight", "Nine" })[i + 1]
    end
    for i = 0, 25 do
        vkNames[0x41 + i] = string.char(65 + i)
    end
    for i = 0, 23 do
        vkNames[0x70 + i] = "F" .. (i + 1)   -- F1..F24 (F13 = 0x7C, used by tests)
    end

    local function keyEnum(code)
        if typeof(code) == "EnumItem" then
            return code
        end
        if typeof(code) == "string" then
            local ok, item = pcall(function()
                return Enum.KeyCode[code]
            end)
            if ok and typeof(item) == "EnumItem" then
                return item
            end
            return nil
        end

        -- The Windows virtual-key map has to win over the value scan: this
        -- environment numbers KeyCode items differently (Pipe happens to be
        -- 0x7C = VK_F13), so scanning values first turned every F13 keystroke
        -- into a Pipe press and the input tests rejected it as foreign input.
        local name = vkNames[code]
        if name then
            local ok, item = pcall(function()
                return Enum.KeyCode[name]
            end)
            if ok and typeof(item) == "EnumItem" then
                return item
            end
        end

        for _, item in ipairs(Enum.KeyCode:GetEnumItems()) do
            if item.Value == code then
                return item
            end
        end
    end

    local function keyEvent(code, down)
        -- VIM first, focused or not (same rationale as pressButton): the
        -- OS fallback interprets `code` as a Win32 VK while callers pass
        -- Enum.KeyCode values (E=101 here vs 69 there), so focused skill
        -- keys fired the wrong key. The fallback still returns true so
        -- wrappers do not immediately retry it (double press, and for
        -- keyclick a lost frame gap).
        local v = getVim()
        if v then
            local enum = keyEnum(code)
            if enum then
                local ok = pcall(v.SendKeyEvent, v, down, enum, false, game)
                if ok then
                    unlock()
                    return true
                end
            end
        end
        local fn = down and orig.keypress or orig.keyrelease
        if fn then
            fn(code)
            return true
        end
        return false
    end

    local releaseStale = function() end

    genv.mousemoveabs = function(x, y)
        releaseStale()
        move(math.floor(x + 0.5), math.floor(y + 0.5))
    end

    -- kept for diagnostics: the raw OS wheel path (SendInput + window message)
    genv.__mousescroll_os = orig.mousescroll

    -- Mouse buttons were still going through the raw OS path, which needs the
    -- game to own the foreground and produced no InputBegan at all when it did
    -- not. The VirtualInputManager route works unfocused and, with
    -- gameProcessedEvent cleared, also updates IsMouseButtonPressed.
    -- VirtualInputManager numbers the buttons from zero: 0 is the left button,
    -- 1 the right and 2 the middle. Passing the usual 1/2/3 made mouse1press fire
    -- a MouseButton2 event, which every detection harness flags as foreign input
    -- and then skips the test with "the mouse was being used".
    local function pressButton(index, down)
        -- VirtualInputManager first, focused or not: it feeds Roblox's own
        -- input stack, so the held state (IsMouseButtonPressed) and tool
        -- Activated fire deterministically. The focused OS path below
        -- (orig.* -> SendInput) depends on the real cursor position and
        -- foreground window at call time and intermittently loses the
        -- held-button state that autofarm swing loops poll every frame --
        -- teleports and quest clicks still worked there because they only
        -- need a transient InputBegan, which PostMessage alone produces.
        -- Current clients reject the Enum button form ("Unable to cast
        -- UserInputType to int"); the numeric form with the game parent
        -- is the one that lands.
        local v = getVim()
        if v then
            local x, y = cursor()
            local ok = pcall(v.SendMouseButtonEvent, v, x, y, index - 1, down, game, 1)
            if ok then
                unlock()
                return ok
            end
        end
        if __client_focused and __client_focused() then
            local map = {
                [1] = down and orig.mouse1press or orig.mouse1release,
                [2] = down and orig.mouse2press or orig.mouse2release,
            }
            if map[index] then
                return map[index]()
            end
        end
        return false
    end

    genv.mouse1press = function() pressButton(1, true) end
    genv.mouse1release = function() pressButton(1, false) end
    -- A click must span a frame boundary: down+up injected back-to-back in
    -- the same tick collapse into a single input state change and game
    -- InputBegan handlers (tool swings) never see the press. Yield between
    -- press and release, like keyclick already does.
    genv.mouse1click = function()
        pressButton(1, true)
        task.wait()
        pressButton(1, false)
    end
    genv.mouse2press = function() pressButton(2, true) end
    genv.mouse2release = function() pressButton(2, false) end
    genv.mouse2click = function()
        pressButton(2, true)
        task.wait()
        pressButton(2, false)
    end
    genv.mouse3press = function() pressButton(3, true) end
    genv.mouse3release = function() pressButton(3, false) end
    genv.mouse3click = function()
        pressButton(3, true)
        task.wait()
        pressButton(3, false)
    end

    -- Scripts commonly reach for services as bare globals (UserInputService,
    -- Players, RunService...). Without them the first `UserInputService.InputBegan`
    -- line dies with "attempt to index nil", which is exactly what hubs report.
    for _, serviceName in ipairs({
        "Players", "UserInputService", "RunService", "TweenService", "HttpService",
        "Lighting", "ReplicatedStorage", "ReplicatedFirst", "StarterGui", "StarterPack",
        "SoundService", "ContentProvider", "ContextActionService", "GuiService",
        "TextService", "TeleportService", "CollectionService", "PathfindingService",
        "Teams", "Chat", "MarketplaceService", "LocalizationService",
        "HapticService", "VRService", "Stats", "GroupService", "BadgeService",
    }) do
        if genv[serviceName] == nil then
            local ok, service = pcall(function()
                return game:GetService(serviceName)
            end)
            if ok and service ~= nil then
                genv[serviceName] = service
            end
        end
    end

    genv.mousemoverel = function(dx, dy)
        local x, y = cursor()
        move(x + math.floor(dx + 0.5), y + math.floor(dy + 0.5))
    end

    genv.mousescroll = function(delta)
        -- A wheel event only reaches UserInputService while the window owns the
        -- foreground, and VirtualInputManager clamps every notch to +1 so a
        -- scroll down zoomed in exactly like a scroll up. Use the real Win32
        -- wheel directly when the client is already in front, otherwise borrow
        -- the foreground for a single frame through the native cycle helper and
        -- give it straight back.
        if __client_focused and __client_focused() then
            return orig.mousescroll(delta)
        end
        -- VirtualInputManager first while unfocused: its wheel API takes a
        -- boolean isForwardScroll, not a delta, so passing the numeric delta
        -- (always truthy) scrolled up for every call. One notch per call.
        local v = getVim()
        if v then
            local x, y = cursor()
            if pcall(v.SendMouseWheelEvent, v, x, y, delta > 0, game) then
                unlock()
                return
            end
        end
        if __wheel_os_cycle and __wheel_os_cycle(delta) then
            return
        end
        return orig.mousescroll(delta)
    end

    genv.keypress = function(code)
        if not keyEvent(code, true) then
            return orig.keypress(code)
        end
    end

    genv.keyrelease = function(code)
        if not keyEvent(code, false) then
            return orig.keyrelease(code)
        end
    end

    genv.keyclick = function(code)
        if not keyEvent(code, true) then
            return orig.keyclick(code)
        end
        task.wait()
        keyEvent(code, false)
    end

    -- RegisterSnakeCaseAliases ran before this chunk and copied the raw C
    -- input functions under snake_case names; re-export the Lua overrides
    -- so mouse1_click/key_click/etc. don't stay frozen to the C++ semantics.
    for snake, camel in pairs({
        key_click = "keyclick",
        key_press = "keypress",
        key_release = "keyrelease",
        mouse1_click = "mouse1click",
        mouse1_press = "mouse1press",
        mouse1_release = "mouse1release",
        mouse2_click = "mouse2click",
        mouse2_press = "mouse2press",
        mouse2_release = "mouse2release",
        mouse_move_abs = "mousemoveabs",
        mouse_move_rel = "mousemoverel",
        mouse_scroll = "mousescroll",
    }) do
        if genv[camel] then
            genv[snake] = genv[camel]
        end
    end

    -- Blox Fruits quest UI shim: current clients render the active quest
    -- under PlayerGui.HUDRoot...QuestWindow, but autofarm hubs (Banana Hub
    -- and similar) detect the taken quest through the legacy paths
    -- PlayerGui.Main.Quest and PlayerGui.TrackedQuestFrame, which no
    -- longer exist. Their farm loops therefore never leave the quest NPC.
    -- Recreate those legacy objects (only when the current BF quest
    -- window structure is present) and mirror its visibility/title into
    -- them. Client-local GUI only; no-op in every other game.
    pcall(task.spawn, function()
        -- Self-healing loop: re-resolve PlayerGui every tick and (re)install
        -- the legacy objects whenever the current BF HUD structure is
        -- present but they are missing. Env init can run before the player
        -- or GUI replicates, and teleports recreate PlayerGui, so a
        -- one-shot install at init silently misses its window (live tests:
        -- TrackedQuestFrame never appeared). Guarded by the HUDRoot
        -- signature so other games are
        -- untouched; QuestWindow itself may only appear once a quest is
        -- taken, so its absence just mirrors "not visible".
        local PlayersSvc = game:GetService("Players")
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
        local function findTitle(win)
            local direct = win:FindFirstChild("Title_1")
            if direct and direct:IsA("TextLabel") then
                return direct
            end
            for _, d in ipairs(win:GetDescendants()) do
                if d:IsA("TextLabel") and (d.Text:find("Defeat") or d.Text:find("%(%d+/%d+%)")) then
                    return d
                end
            end
            return nil
        end
        while true do
            local player = PlayersSvc.LocalPlayer
            local pg = player and player.PlayerGui
            if pg then
                -- Gate on HUDRoot alone: CoreSafeArea/QuestWindow may only
                -- be created once a quest is taken, which is exactly when
                -- the hub starts reading the legacy paths. Sync below
                -- tolerates a missing QuestWindow (mirrors "no quest").
                local hud = pg:FindFirstChild("HUDRoot")
                if hud then
                    local mainGui = pg:FindFirstChild("Main")
                    if not mainGui then
                        mainGui = Instance.new("ScreenGui")
                        mainGui.Name = "Main"
                        mainGui.Parent = pg
                    end
                    local quest = ensureChild(mainGui, "Frame", "Quest")
                    local container = ensureChild(quest, "Frame", "Container")
                    local questTitle = ensureChild(container, "Frame", "QuestTitle")
                    local titleLabel = ensureChild(questTitle, "TextLabel", "Title")
                    local tracked = pg:FindFirstChild("TrackedQuestFrame")
                    if not tracked then
                        tracked = Instance.new("ScreenGui")
                        tracked.Name = "TrackedQuestFrame"
                        tracked.Parent = pg
                    end
                    local trackedFrame = ensureChild(tracked, "Frame", "Frame")
                    local header = ensureChild(trackedFrame, "Frame", "header")
                    local headerText = ensureChild(header, "TextLabel", "textLabel")
                    local win = hud
                    for _, name in ipairs({ "Root", "HUD", "CoreSafeArea", "QuestWindow" }) do
                        win = win and win:FindFirstChild(name)
                    end
                    local vis = false
                    local titleText = ""
                    if win then
                        vis = win.Visible == true
                        local t = findTitle(win)
                        if t then
                            titleText = t.Text
                        end
                    end
                    quest.Visible = vis
                    titleLabel.Text = titleText
                    tracked.Enabled = vis
                    trackedFrame.Visible = vis
                    headerText.Text = titleText
                end
            end
            task.wait(0.1)
        end
    end)
end)
