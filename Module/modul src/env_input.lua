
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

    
    
    
    local function unlock()
        if uis.MouseBehavior ~= Enum.MouseBehavior.Default then
            pcall(function()
                uis.MouseBehavior = Enum.MouseBehavior.Default
            end)
        end
    end

    
    
    
    
    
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
        vkNames[0x70 + i] = "F" .. (i + 1)   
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

    
    genv.__mousescroll_os = orig.mousescroll

    
    
    
    
    
    
    
    
    local function pressButton(index, down)
        
        
        
        
        
        
        
        
        
        
        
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
        
        
        
        
        
        
        if __client_focused and __client_focused() then
            return orig.mousescroll(delta)
        end
        
        
        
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

    
    
    
    
    
    
    
    
    pcall(task.spawn, function()
        
        
        
        
        
        
        
        
        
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
