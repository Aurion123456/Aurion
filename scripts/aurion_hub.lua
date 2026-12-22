--!nocheck
--[[
    AURION V1 HUB v1.2.0 — single-file universal script hub

    Flow on execute
      1. Detects the running experience from PlaceId / UniverseId, with a live
         product-name lookup for alt places and server copies.
      2. Launches the dedicated script for every mapped game in GAMES.
      3. When the experience is not mapped, enables the built-in Universal
         Aimbot: camera lock or silent aim, sticky target lock, FOV ring,
         smoothing, ping-compensated prediction, ForceField skip, team check,
         wall check, optional triggerbot.

    Loader
      No shared third-party loader. A per-game `url` (or a loader URL set in
      Settings) is fetched directly; otherwise the best ScriptBlox script
      for the game's PlaceId is resolved at launch time (verified/keyless
      preferred) and executed from its ScriptBlox raw payload.

    Custom games
      aurion_hub/games.json takes an array of objects:
        {"name":"My Game","ids":[123,456],"tag":"Custom","match":["My Game"],"url":"https://..."}
      ids / url / tag are optional; ids override built-in IDs on collision.

    Notes
      Re-executing unloads the previous copy first (render step unbound,
      metatable hook restored, GUI destroyed).
      Settings live in aurion_hub/settings.json (executor workspace folder).
--]]

local env = (getgenv and getgenv()) or _G
if type(env.AurionHub) == "table" and type(env.AurionHub.Unload) == "function" then
    pcall(env.AurionHub.Unload)
end

local function boot()
    -- =====================================================================
    -- 1. CONFIG + DEFAULTS
    -- =====================================================================
    local CONFIG = {
        Name = "Aurion V1 Hub",
        Version = "1.2.0",
        SaveFolder = "aurion_hub",
        SavePath = "aurion_hub/settings.json",
        GamesPath = "aurion_hub/games.json",
        MaxCustomGames = 200,
        WindowW = 660,
        WindowH = 440,
    }

    local DEFAULTS = {
        autoLaunch = true,
        universalFallback = true,
        menuKey = "RightShift",
        loaderUrl = "",
        windowPos = { xs = 0.5, xo = 0, ys = 0.5, yo = 0 },
        aim = {
            enabled = true,
            mode = "Hold", -- Hold | Toggle | Always
            key = "X",
            fov = 140,
            smoothing = 0.22,
            maxDistance = 420,
            part = "Head", -- Head | Torso | Nearest
            prediction = 0.12,
            teamCheck = true,
            wallCheck = false,
            sticky = true,
            pingComp = false,
            ignoreForceField = true,
            triggerbot = false,
            triggerDelay = 0.08,
            silentAim = false,
            showFov = true,
            showLine = true,
            showLabel = true,
        },
    }

    local AIM_MODES = { "Hold", "Toggle", "Always" }
    local AIM_PARTS = { "Head", "Torso", "Nearest" }
    local COLORS = {
        window = Color3.fromRGB(11, 11, 14),
        panel = Color3.fromRGB(18, 18, 22),
        panel2 = Color3.fromRGB(24, 24, 29),
        raised = Color3.fromRGB(31, 31, 38),
        border = Color3.fromRGB(40, 40, 48),
        text = Color3.fromRGB(244, 244, 247),
        muted = Color3.fromRGB(138, 138, 150),
        faint = Color3.fromRGB(88, 88, 100),
        ink = Color3.fromRGB(10, 10, 12),
        track = Color3.fromRGB(34, 34, 41),
        ok = Color3.fromRGB(112, 224, 140),
        warn = Color3.fromRGB(255, 196, 87),
        error = Color3.fromRGB(255, 99, 99),
    }
    local TAG_COLORS = {
        Fighting = Color3.fromRGB(255, 104, 104),
        Anime = Color3.fromRGB(255, 152, 84),
        Farming = Color3.fromRGB(112, 224, 140),
        Simulator = Color3.fromRGB(122, 172, 255),
        Survival = Color3.fromRGB(255, 196, 87),
        Sports = Color3.fromRGB(104, 214, 214),
        Social = Color3.fromRGB(238, 132, 208),
        Minigame = Color3.fromRGB(174, 148, 255),
        Custom = Color3.fromRGB(150, 160, 175),
    }

    -- =====================================================================
    -- 2. SERVICES + ENVIRONMENT
    -- =====================================================================
    local Players = game:GetService("Players")
    local RunService = game:GetService("RunService")
    local UserInputService = game:GetService("UserInputService")
    local TweenService = game:GetService("TweenService")
    local HttpService = game:GetService("HttpService")
    local MarketplaceService = game:GetService("MarketplaceService")
    local Workspace = game:GetService("Workspace")

    local LocalPlayer = Players.LocalPlayer
    if not LocalPlayer then
        local waited = 0
        while not Players.LocalPlayer and waited < 10 do
            task.wait(0.1)
            waited = waited + 0.1
        end
        LocalPlayer = Players.LocalPlayer
    end

    local function pickFont(name, fallback)
        local ok, font = pcall(function()
            return Enum.Font[name]
        end)
        if ok and font then
            return font
        end
        return Enum.Font[fallback]
    end

    local FONT_REG = pickFont("Gotham", "SourceSans")
    local FONT_MED = pickFont("GothamMedium", "SourceSansSemibold")
    local FONT_BOLD = pickFont("GothamBold", "SourceSansBold")

    -- =====================================================================
    -- 3. SMALL UTILITIES
    -- =====================================================================
    local function deepCopy(value)
        if type(value) ~= "table" then
            return value
        end
        local out = {}
        for k, v in pairs(value) do
            out[k] = deepCopy(v)
        end
        return out
    end

    -- Copies only same-typed fields from src into dst (defaults table), so a
    -- hand-edited or stale JSON file can never inject bad types.
    local function mergeDefaults(dst, src)
        if type(src) ~= "table" then
            return
        end
        for key, default in pairs(dst) do
            local incoming = src[key]
            if incoming ~= nil then
                if type(default) == "table" and type(incoming) == "table" then
                    mergeDefaults(default, incoming)
                elseif type(incoming) == type(default) then
                    if type(default) ~= "number" or (incoming == incoming and incoming ~= math.huge and incoming ~= -math.huge) then
                        dst[key] = incoming
                    end
                end
            end
        end
    end

    local function normalizeName(raw)
        local s = tostring(raw or ""):lower()
        s = s:gsub("%b[]", " "):gsub("%b()", " "):gsub("%b{}", " ")
        s = s:gsub("[^%w]+", " ")
        s = s:gsub("^%s+", ""):gsub("%s+$", "")
        return s
    end

    local function writeFileSafe(path, data)
        if type(writefile) ~= "function" then
            return
        end
        pcall(writefile, path, data)
    end

    local function readFileSafe(path)
        if type(readfile) ~= "function" then
            return nil
        end
        local ok, data = pcall(readfile, path)
        if ok and type(data) == "string" then
            return data
        end
        return nil
    end

    local function ensureFolder(path)
        if type(makefolder) == "function" and type(isfolder) == "function" then
            local ok, exists = pcall(isfolder, path)
            if ok and not exists then
                pcall(makefolder, path)
            end
        end
    end

    -- =====================================================================
    -- 4. GAME REGISTRY (82 games)
    -- ids  = UniverseId / PlaceId values verified against Roblox search
    -- match = normalized product names, used only when IDs do not match
    -- =====================================================================
    local GAMES = {
        -- Combat
        { id = "tsb", name = "The Strongest Battlegrounds", tag = "Fighting", ids = { 10449761463, 3808081382 }, match = { "The Strongest Battlegrounds" } },
        { id = "bladeball", name = "Blade Ball", tag = "Fighting", ids = { 13772394625, 4777817887 }, match = { "Blade Ball" } },
        { id = "rivals", name = "Rivals", tag = "Fighting", ids = { 17625359962, 6035872082 }, match = { "Rivals" } },
        { id = "hypershot", name = "Hypershot", tag = "Fighting", ids = { 17516596118, 5995470825 }, match = { "Hypershot" } },
        { id = "bloxstrike", name = "BloxStrike", tag = "Fighting", ids = { 114234929420007, 7633926880 }, match = { "BloxStrike" } },
        { id = "jujutsu", name = "Jujutsu Shenanigans", tag = "Fighting", ids = { 9391468976, 3508322461 }, match = { "Jujutsu Shenanigans" } },
        { id = "standout", name = "Stand Out", tag = "Fighting", ids = { 128828638194450, 8172250815 }, match = { "Stand Out" } },
        { id = "gakuran", name = "Gakuran", tag = "Fighting", ids = { 130124197700359, 10769832813 }, match = { "Gakuran", "Gakuran Battle" } },
        { id = "arsenal", name = "Arsenal", tag = "Fighting", ids = { 286090429 }, match = { "Arsenal" } },
        { id = "phantomforces", name = "Phantom Forces", tag = "Fighting", ids = { 292439477 }, match = { "Phantom Forces" } },
        { id = "combatwarriors", name = "Combat Warriors", tag = "Fighting", ids = { 4282985734 }, match = { "Combat Warriors" } },
        { id = "heroesbattlegrounds", name = "Heroes Battlegrounds", tag = "Fighting", ids = { 13076380114 }, match = { "Heroes Battlegrounds" } },
        { id = "untitledboxing", name = "Untitled Boxing Game", tag = "Fighting", ids = { 13621938427 }, match = { "Untitled Boxing Game" } },
        { id = "dragonballrage", name = "Dragon Ball Rage", tag = "Fighting", ids = { 71315343 }, match = { "Dragon Ball Rage" } },
        -- Anime
        { id = "aotr", name = "Attack on Titan Revolution", tag = "Anime", ids = { 13379208636, 4658598196 }, match = { "Attack on Titan Revolution" } },
        { id = "animecrusaders", name = "Anime Crusaders X", tag = "Anime", ids = { 107573139811370, 7660436108 }, match = { "Anime Crusaders X" } },
        { id = "animeadventures", name = "Anime Adventures", tag = "Anime", ids = { 8304191830, 3183403065 }, match = { "Anime Adventures" } },
        { id = "animeexpedition", name = "Anime Expeditions", tag = "Anime", ids = { 84515722934860, 7613921865 }, match = { "Anime Expeditions" } },
        { id = "kinglegacy", name = "King Legacy", tag = "Anime", ids = { 4520749081, 1451439645 }, match = { "King Legacy" } },
        { id = "slayers2", name = "Project Slayers 2", tag = "Anime", ids = { 16205713724, 5595353122 }, match = { "Project Slayers 2", "Slayers 2" } },
        { id = "animevanguards", name = "Anime Vanguards", tag = "Anime", ids = { 16146832113 }, match = { "Anime Vanguards", "Vanguards: Trail of the Saint" } },
        { id = "animeroyale", name = "Anime Royale", tag = "Anime", ids = { 16347800591 }, match = { "Anime Royale" } },
        { id = "grandpieceonline", name = "Grand Piece Online", tag = "Anime", ids = { 1730877806 }, match = { "Grand Piece Online" } },
        { id = "jujutsuinfinite", name = "Jujutsu Infinite", tag = "Anime", ids = { 18505741738 }, match = { "Jujutsu Infinite" } },
        { id = "sakurastand", name = "Sakura Stand", tag = "Anime", ids = { 8534845015 }, match = { "Sakura Stand" } },
        { id = "untitledaot", name = "Untitled Attack on Titan", tag = "Anime", ids = { 6125809531 }, match = { "Untitled Attack on Titan" } },
        -- Farming
        { id = "bloxfruits", name = "Blox Fruits", tag = "Farming", ids = { 2753915549, 994732206, 4442272183, 7441597226 }, match = { "Blox Fruits" } },
        { id = "stealanegg", name = "Steal An Egg", tag = "Farming", ids = { 107778070777162, 10563114921 }, match = { "Steal An Egg" } },
        { id = "breakstealegg", name = "Break and Steal an Egg", tag = "Farming", ids = { 114326934417838, 10765288803 }, match = { "Break and Steal an Egg" } },
        { id = "throwfood", name = "Throw Food For Animals", tag = "Farming", ids = { 120219252362013, 10766972131 }, match = { "Throw Food For Animals" } },
        { id = "shootarrows", name = "Shoot Arrows For Animals", tag = "Farming", ids = { 128749725449995, 10774784939 }, match = { "Shoot Arrows For Animals" } },
        { id = "throwaseed", name = "Throw a Seed", tag = "Farming", ids = { 129081220403721, 10775182046 }, match = { "Throw a Seed" } },
        { id = "snipeanimals", name = "Snipe For Animals", tag = "Farming", ids = { 134649509355224, 10776692342 }, match = { "Snipe For Animals" } },
        { id = "theforge", name = "The Forge", tag = "Farming", ids = { 76558904092080, 7671049560 }, match = { "The Forge" } },
        { id = "fisch", name = "Fisch", tag = "Farming", ids = { 16732694052, 5750914919 }, match = { "Fisch" } },
        { id = "deepfishing", name = "Deep Fishing", tag = "Farming", ids = { 132239307080610, 10526853622, 104809236710028, 10774340063 }, match = { "Deep Fishing" } },
        { id = "fishit", name = "Fish It!", tag = "Farming", ids = { 121864768012064, 6701277882 }, match = { "Fish It" } },
        { id = "growagarden", name = "Grow a Garden", tag = "Farming", ids = { 126884695634066, 7436755782 }, match = { "Grow a Garden" } },
        { id = "voxseas", name = "Vox Seas", tag = "Farming", ids = { 104067066727140, 7174773198 }, match = { "Vox Seas" } },
        -- Simulator
        { id = "ps99", name = "Pet Simulator 99", tag = "Simulator", ids = { 8737899170, 3317771874 }, match = { "Pet Simulator 99" } },
        { id = "beeswarm", name = "Bee Swarm Simulator", tag = "Simulator", ids = { 1537690962, 601130232 }, match = { "Bee Swarm Simulator" } },
        { id = "omegaevolution", name = "Omega Evolution", tag = "Simulator", ids = { 130257449927348, 10769719552 }, match = { "Omega Evolution" } },
        { id = "rideapet", name = "Ride A Pet", tag = "Simulator", ids = { 124216119978534, 10035204815 }, match = { "Ride A Pet" } },
        { id = "digandclean", name = "Dig & Clean", tag = "Simulator", ids = { 83038462357724, 10475794799 }, match = { "Dig & Clean", "Dig and Clean" } },
        { id = "petsimx", name = "Pet Simulator X", tag = "Simulator", ids = { 6284583030 }, match = { "Pet Simulator X" } },
        { id = "bgsinfinity", name = "Bubble Gum Simulator Infinity", tag = "Simulator", ids = { 85896571713843 }, match = { "Bubble Gum Simulator Infinity" } },
        { id = "musclelegends", name = "Muscle Legends", tag = "Simulator", ids = { 3623096087 }, match = { "Muscle Legends" } },
        { id = "armwrestle", name = "Arm Wrestle Simulator", tag = "Simulator", ids = { 13127800756 }, match = { "Arm Wrestle Simulator" } },
        -- Survival
        { id = "99nights", name = "99 Nights in the Forest", tag = "Survival", ids = { 79546208627805, 7326934954 }, match = { "99 Nights in the Forest" } },
        { id = "staythenight", name = "Stay the Night", tag = "Survival", ids = { 93349291960708, 10771533429 }, match = { "Stay the Night" } },
        { id = "violencedistrict", name = "Violence District", tag = "Survival", ids = { 93978595733734, 6739698191 }, match = { "Violence District" } },
        { id = "fleefacility", name = "Flee the Facility", tag = "Survival", ids = { 893973440, 372226183 }, match = { "Flee the Facility" } },
        { id = "doors", name = "DOORS", tag = "Survival", ids = { 6516141723, 2440500124 }, match = { "DOORS" } },
        { id = "dontsplash", name = "DONT SPLASH", tag = "Survival", ids = { 119958473240233, 10771421858 }, match = { "DONT SPLASH" } },
        { id = "rivermiles", name = "100 Miles Down the River", tag = "Survival", ids = { 95105291546154, 10770526777 }, match = { "100 Miles Down the River" } },
        { id = "forsaken", name = "Forsaken", tag = "Survival", ids = { 18687417158, 6331902150 }, match = { "Forsaken" } },
        { id = "animalhospital", name = "Animal Hospital", tag = "Survival", ids = { 78515283254292, 10148749921 }, match = { "Animal Hospital" } },
        { id = "piggy", name = "Piggy", tag = "Survival", ids = { 4623386862 }, match = { "Piggy" } },
        { id = "naturaldisaster", name = "Natural Disaster Survival", tag = "Survival", ids = { 189707 }, match = { "Natural Disaster Survival" } },
        { id = "deepwoken", name = "Deepwoken", tag = "Survival", ids = { 4111023553 }, match = { "Deepwoken" } },
        -- Sports
        { id = "volleyball", name = "Volleyball Legends", tag = "Sports", ids = { 73956553001240, 6931042565 }, match = { "Volleyball Legends" } },
        { id = "ragdollsoccer", name = "Ragdoll Soccer", tag = "Sports", ids = { 106931373443671, 10770730129 }, match = { "Ragdoll Soccer" } },
        { id = "practicalbball", name = "Practical Basketball", tag = "Sports", ids = { 80681221431821, 7529591378 }, match = { "Practical Basketball" } },
        { id = "illegalsoccer", name = "Illegal Soccer", tag = "Sports", ids = { 126987974021910, 10155360168 }, match = { "Illegal Soccer" } },
        { id = "bladeleague", name = "Blade League", tag = "Sports", ids = { 80316691895873 }, match = { "Blade League" } },
        -- Social
        { id = "brookhaven", name = "Brookhaven RP", tag = "Social", ids = { 4924922222, 1686885941 }, match = { "Brookhaven" } },
        { id = "adoptme", name = "Adopt Me!", tag = "Social", ids = { 920587237, 383310974 }, match = { "Adopt Me" } },
        { id = "dti", name = "Dress To Impress", tag = "Social", ids = { 15101393044, 5203828273 }, match = { "Dress To Impress" } },
        -- Minigames
        { id = "mm2", name = "Murder Mystery 2", tag = "Minigame", ids = { 142823291, 66654135 }, match = { "Murder Mystery 2" } },
        { id = "evade", name = "Evade", tag = "Minigame", ids = { 9872472334, 3647333358 }, match = { "Evade" } },
        { id = "inkgame", name = "Ink Game", tag = "Minigame", ids = { 99567941238278, 7008097940 }, match = { "Ink Game" } },
        { id = "jailbreak", name = "Jailbreak", tag = "Minigame", ids = { 606849621, 245662005 }, match = { "Jailbreak" } },
        { id = "hussvalley", name = "Huss Valley", tag = "Minigame", ids = { 107535308163741, 10764627709 }, match = { "Huss Valley" } },
        { id = "oneblockhorrors", name = "One Block Horrors But Gun", tag = "Minigame", ids = { 100292535792154, 10781071412 }, match = { "One Block Horrors But Gun" } },
        { id = "cameraman", name = "Cameraman Tower Defense", tag = "Minigame", ids = { 139863128327647, 10786759910 }, match = { "Cameraman Tower Defense" } },
        { id = "criminalsim", name = "Criminal Simulator", tag = "Minigame", ids = { 83048653078891, 10769851460 }, match = { "Criminal Simulator" } },
        { id = "towerofhell", name = "Tower of Hell", tag = "Minigame", ids = { 1962086868 }, match = { "Tower of Hell" } },
        { id = "barrysprison", name = "Barry's Prison Run", tag = "Minigame", ids = { 8712817601 }, match = { "Barry's Prison Run" } },
        { id = "allstartd", name = "All Star Tower Defense", tag = "Minigame", ids = { 4996049426 }, match = { "All Star Tower Defense" } },
        { id = "towersimulator", name = "Tower Defense Simulator", tag = "Minigame", ids = { 3260590327 }, match = { "Tower Defense Simulator" } },
        { id = "toilettd", name = "Toilet Tower Defense", tag = "Minigame", ids = { 13775256536 }, match = { "Toilet Tower Defense" } },
        { id = "slapbattles", name = "Slap Battles", tag = "Minigame", ids = { 6403373529 }, match = { "Slap Battles" } },
    }

    -- Game entries get normalized match keys, an accent color and index slots.
    -- Custom entries from aurion_hub/games.json are validated, appended and
    -- indexed after the built-ins; later entries override colliding IDs.
    local IndexById, IndexBySlug = {}, {}

    local function prepareEntry(entry)
        entry._color = TAG_COLORS[entry.tag] or COLORS.text
        entry._matchNorm = {}
        for _, m in ipairs(entry.match or {}) do
            local norm = normalizeName(m)
            if norm ~= "" then
                table.insert(entry._matchNorm, norm)
            end
        end
    end

    local function rebuildIndexes()
        IndexById, IndexBySlug = {}, {}
        for _, entry in ipairs(GAMES) do
            IndexBySlug[entry.id] = entry
            for _, id in ipairs(entry.ids) do
                IndexById[id] = entry
            end
        end
    end

    local function loadCustomGames()
        local raw = readFileSafe(CONFIG.GamesPath)
        if raw == nil then
            ensureFolder(CONFIG.SaveFolder)
            writeFileSafe(CONFIG.GamesPath, "[]")
            return 0
        end
        local ok, decoded = pcall(function()
            return HttpService:JSONDecode(raw)
        end)
        if not ok or type(decoded) ~= "table" then
            return 0
        end
        local slugTaken = {}
        for _, entry in ipairs(GAMES) do
            slugTaken[entry.id] = true
        end
        local added = 0
        for _, item in ipairs(decoded) do
            if added >= CONFIG.MaxCustomGames then
                break
            end
            if type(item) == "table" and type(item.name) == "string" then
                local name = item.name:match("^%s*(.-)%s*$")
                if #name > 0 and #name <= 48 then
                    local ids = {}
                    if type(item.ids) == "table" then
                        for _, id in ipairs(item.ids) do
                            if type(id) == "number" and id == id and id >= 1 and id <= 9e15 and #ids < 8 then
                                table.insert(ids, math.floor(id))
                            end
                        end
                    end
                    local matchList = {}
                    if type(item.match) == "table" then
                        for _, m in ipairs(item.match) do
                            if type(m) == "string" and #m > 0 and #m <= 64 and #matchList < 8 then
                                table.insert(matchList, m)
                            end
                        end
                    end
                    if #matchList == 0 then
                        table.insert(matchList, name)
                    end
                    if #matchList > 0 then
                        local slug
                        if type(item.id) == "string" then
                            local candidate = item.id:lower():gsub("[^%w_%-]+", "_"):gsub("^_+", ""):gsub("_+$", "")
                            if #candidate > 0 and #candidate <= 32 and not slugTaken[candidate] then
                                slug = candidate
                            end
                        end
                        if not slug then
                            slug = "custom_" .. tostring(#GAMES + 1)
                            while slugTaken[slug] do
                                slug = slug .. "_x"
                            end
                        end
                        slugTaken[slug] = true
                        local tag = "Custom"
                        if type(item.tag) == "string" then
                            local cleaned = item.tag:match("^%s*(.-)%s*$")
                            if #cleaned > 0 and #cleaned <= 16 then
                                tag = cleaned
                            end
                        end
                        local url = nil
                        if type(item.url) == "string" then
                            local candidate = item.url:match("^%s*(.-)%s*$")
                            if #candidate > 0 and #candidate <= 512 and (candidate:sub(1, 8) == "https://" or candidate:sub(1, 7) == "http://") then
                                url = candidate
                            end
                        end
                        local entry = {
                            id = slug,
                            name = name,
                            tag = tag,
                            ids = ids,
                            match = matchList,
                            url = url,
                            _custom = true,
                        }
                        prepareEntry(entry)
                        table.insert(GAMES, entry)
                        added = added + 1
                    end
                end
            end
        end
        return added
    end

    for _, entry in ipairs(GAMES) do
        prepareEntry(entry)
    end
    rebuildIndexes()
    local CustomGameCount = loadCustomGames()
    if CustomGameCount > 0 then
        rebuildIndexes()
    end

    local function matchGameByName(rawName)
        local n = normalizeName(rawName)
        if n == "" then
            return nil
        end
        local best, bestScore = nil, 0
        for _, entry in ipairs(GAMES) do
            for _, m in ipairs(entry._matchNorm) do
                local score = 0
                if n == m then
                    score = 3
                elseif #n > #m and n:sub(1, #m) == m and n:sub(#m + 1, #m + 1) == " " then
                    score = 2
                elseif #m >= 12 and n:find(m, 1, true) then
                    score = 1
                end
                if score > bestScore then
                    best, bestScore = entry, score
                end
            end
        end
        return best, bestScore
    end

    local function detectById()
        local placeId, gameId = game.PlaceId, game.GameId
        local hit = IndexById[placeId]
        if hit then
            return hit, "PlaceId " .. tostring(placeId)
        end
        hit = IndexById[gameId]
        if hit then
            return hit, "Universe " .. tostring(gameId)
        end
        return nil
    end

    local function httpGet(url)
        local httpOk, httpBody = pcall(function()
            return game:HttpGet(url)
        end)
        if httpOk and type(httpBody) == "string" then
            return httpBody
        end
        if type(http_request) == "function" then
            local ok2, resp = pcall(http_request, { Url = url, Method = "GET" })
            if ok2 and type(resp) == "table" and type(resp.Body) == "string" then
                return resp.Body
            end
        end
        if type(request) == "function" then
            local ok3, resp = pcall(request, { Url = url, Method = "GET" })
            if ok3 and type(resp) == "table" and type(resp.Body) == "string" then
                return resp.Body
            end
        end
        error("HTTP GET failed: " .. tostring(httpBody or "no HTTP API"))
    end

    local function fetchProductName()
        local ok, info = pcall(function()
            return MarketplaceService:GetProductInfo(game.PlaceId)
        end)
        if ok and type(info) == "table" and type(info.Name) == "string" then
            return info.Name
        end
        return nil
    end

    -- Forward declarations for closures defined further down.
    local Notify, RefreshWidgets, ShowTab, SetMenuVisible, scheduleAutoLaunch

    -- =====================================================================
    -- 5. STATE + PERSISTED SETTINGS
    -- =====================================================================
    local State = {
        cfg = deepCopy(DEFAULTS),
        game = nil,
        detectReason = nil,
        productName = nil,
        launched = nil,
        menuVisible = true,
        currentTab = "home",
        gamesTag = "All",
        binding = nil,
        screenGui = nil,
        overlay = nil,
        toastLayer = nil,
        window = nil,
        tabs = {},
        navItems = {},
        refresh = {},
        connections = {},
        updateHome = nil,
        autoHandled = false,
        unloaded = false,
        aim = nil,
        saveToken = 0,
    }

    local function track(conn)
        table.insert(State.connections, conn)
        return conn
    end

    local function sanitizeCfg()
        local cfg = State.cfg
        local aim = cfg.aim
        if not table.find(AIM_MODES, aim.mode) then aim.mode = DEFAULTS.aim.mode end
        if not table.find(AIM_PARTS, aim.part) then aim.part = DEFAULTS.aim.part end
        if type(aim.key) ~= "string" or aim.key == "" then aim.key = DEFAULTS.aim.key end
        if type(cfg.menuKey) ~= "string" or cfg.menuKey == "" then cfg.menuKey = DEFAULTS.menuKey end
        if type(cfg.autoLaunch) ~= "boolean" then cfg.autoLaunch = DEFAULTS.autoLaunch end
        if type(cfg.universalFallback) ~= "boolean" then cfg.universalFallback = DEFAULTS.universalFallback end
        if type(cfg.loaderUrl) ~= "string" then
            cfg.loaderUrl = ""
        else
            cfg.loaderUrl = cfg.loaderUrl:match("^%s*(.-)%s*$") or ""
            if #cfg.loaderUrl > 512 or (cfg.loaderUrl ~= "" and cfg.loaderUrl:sub(1, 8) ~= "https://" and cfg.loaderUrl:sub(1, 7) ~= "http://") then
                cfg.loaderUrl = ""
            end
        end
        if cfg.loaderUrl ~= "" and cfg.loaderUrl:lower():find("flowauth", 1, true) then
            cfg.loaderUrl = ""
        end
        local pos = cfg.windowPos
        if type(pos) ~= "table" then
            pos = deepCopy(DEFAULTS.windowPos)
            cfg.windowPos = pos
        end
        pos.xs = (type(pos.xs) == "number" and pos.xs == pos.xs) and math.clamp(pos.xs, -2, 2) or 0.5
        pos.ys = (type(pos.ys) == "number" and pos.ys == pos.ys) and math.clamp(pos.ys, -2, 2) or 0.5
        pos.xo = (type(pos.xo) == "number" and pos.xo == pos.xo) and math.clamp(pos.xo, -8000, 8000) or 0
        pos.yo = (type(pos.yo) == "number" and pos.yo == pos.yo) and math.clamp(pos.yo, -8000, 8000) or 0
        for _, key in ipairs({ "teamCheck", "wallCheck", "sticky", "pingComp", "ignoreForceField", "triggerbot", "silentAim", "showFov", "showLine", "showLabel" }) do
            if type(aim[key]) ~= "boolean" then
                aim[key] = DEFAULTS.aim[key]
            end
        end
        aim.fov = math.clamp(aim.fov, 20, 600)
        aim.smoothing = math.clamp(aim.smoothing, 0.02, 1)
        aim.maxDistance = math.clamp(aim.maxDistance, 50, 2000)
        aim.prediction = math.clamp(aim.prediction, 0, 0.5)
        aim.triggerDelay = math.clamp(aim.triggerDelay, 0.02, 1)
    end

    local function loadSettings()
        local cfg = deepCopy(DEFAULTS)
        local raw = readFileSafe(CONFIG.SavePath)
        if raw and raw ~= "" then
            local ok, decoded = pcall(function()
                return HttpService:JSONDecode(raw)
            end)
            if ok and type(decoded) == "table" then
                mergeDefaults(cfg, decoded)
            end
        end
        State.cfg = cfg
        sanitizeCfg()
    end

    local function saveSettings()
        if type(writefile) ~= "function" then
            return
        end
        ensureFolder(CONFIG.SaveFolder)
        local ok, encoded = pcall(function()
            return HttpService:JSONEncode(State.cfg)
        end)
        if ok and type(encoded) == "string" then
            writeFileSafe(CONFIG.SavePath, encoded)
        end
    end

    local function queueSave()
        State.saveToken = State.saveToken + 1
        local token = State.saveToken
        task.delay(0.35, function()
            if token == State.saveToken and not State.unloaded then
                saveSettings()
            end
        end)
    end

    loadSettings()

    -- =====================================================================
    -- 6. UNIVERSAL AIMBOT
    -- =====================================================================
    local Aim = {
        held = false,
        toggled = false,
        hasTarget = false,
        targetPlayer = nil,
        targetPart = nil,
        point = nil,
        silentActive = false,
        lastTrigger = 0,
        hookInstalled = false,
        hookOk = false,
        hookMt = nil,
        hookOldIndex = nil,
        ring = nil,
        ringStroke = nil,
        line = nil,
        label = nil,
        renderedFov = -1,
        warnedStep = false,
        renderName = "AurionHubAim",
    }
    State.aim = Aim

    local function isVisibleFrom(origin, targetPos, targetChar)
        local params = RaycastParams.new()
        local filterTypeOk = pcall(function()
            params.FilterType = Enum.RaycastFilterType.Exclude
        end)
        if not filterTypeOk then
            pcall(function()
                params.FilterType = Enum.RaycastFilterType.Blacklist
            end)
        end
        local filter = {}
        if LocalPlayer and LocalPlayer.Character then
            table.insert(filter, LocalPlayer.Character)
        end
        if targetChar then
            table.insert(filter, targetChar)
        end
        params.FilterDescendantsInstances = filter
        local result = Workspace:Raycast(origin, targetPos - origin, params)
        return result == nil
    end

    local function partNamed(character, name)
        if not character then
            return nil
        end
        local part = character:FindFirstChild(name)
        if part and part:IsA("BasePart") then
            return part
        end
        return nil
    end

    local function pickAimPart(player, preference)
        local char = player.Character
        if not char then
            return nil
        end
        local hum = char:FindFirstChildOfClass("Humanoid")
        if not hum or hum.Health <= 0 then
            return nil
        end
        if preference == "Head" then
            return partNamed(char, "Head") or partNamed(char, "UpperTorso") or partNamed(char, "Torso") or partNamed(char, "HumanoidRootPart")
        elseif preference == "Torso" then
            return partNamed(char, "UpperTorso") or partNamed(char, "Torso") or partNamed(char, "HumanoidRootPart") or partNamed(char, "Head")
        end
        local camera = Workspace.CurrentCamera
        local camPos = camera and camera.CFrame.Position or Vector3.zero
        local best, bestDist = nil, math.huge
        for _, child in ipairs(char:GetChildren()) do
            if child:IsA("BasePart") then
                local n = child.Name
                if n == "Head" or n == "UpperTorso" or n == "LowerTorso" or n == "Torso" or n == "HumanoidRootPart" then
                    local d = (child.Position - camPos).Magnitude
                    if d < bestDist then
                        best, bestDist = child, d
                    end
                end
            end
        end
        return best
    end

    function Aim.EnsureHook()
        if Aim.hookInstalled then
            return Aim.hookOk
        end
        Aim.hookInstalled = true
        if type(getrawmetatable) ~= "function" or type(setreadonly) ~= "function" then
            Aim.hookOk = false
            return false
        end
        local ok = pcall(function()
            local mt = getrawmetatable(game)
            local oldIndex = mt.__index
            local wrapper = function(self, key)
                if Aim.silentActive and Aim.point then
                    if key == "Hit" or key == "Target" then
                        if typeof(self) == "Instance" and self:IsA("Mouse") then
                            if key == "Target" then
                                return Aim.targetPart
                            end
                            local camera = Workspace.CurrentCamera
                            local origin = camera and camera.CFrame.Position or Vector3.zero
                            return CFrame.lookAt(origin, Aim.point)
                        end
                    end
                end
                return oldIndex(self, key)
            end
            if type(newcclosure) == "function" then
                wrapper = newcclosure(wrapper)
            end
            setreadonly(mt, false)
            mt.__index = wrapper
            setreadonly(mt, true)
            Aim.hookMt = mt
            Aim.hookOldIndex = oldIndex
        end)
        Aim.hookOk = ok
        return ok
    end

    function Aim.RemoveHook()
        if Aim.hookMt and Aim.hookOldIndex then
            pcall(setreadonly, Aim.hookMt, false)
            Aim.hookMt.__index = Aim.hookOldIndex
            pcall(setreadonly, Aim.hookMt, true)
        end
        Aim.hookMt = nil
        Aim.hookOldIndex = nil
        Aim.hookInstalled = false
        Aim.hookOk = false
    end

    function Aim.Step(dt)
        local cfgAim = State.cfg.aim
        local camera = Workspace.CurrentCamera
        if not camera or State.unloaded then
            return
        end

        local active = false
        if cfgAim.enabled then
            if cfgAim.mode == "Always" then
                active = true
            elseif cfgAim.mode == "Toggle" then
                active = Aim.toggled
            else
                active = Aim.held
            end
        end

        local targetPlayer, targetPart, aimPoint, screenPos = nil, nil, nil, nil
        if active and LocalPlayer then
            local center = camera.ViewportSize * 0.5
            local camPos = camera.CFrame.Position
            local teamCheck = cfgAim.teamCheck and LocalPlayer.Team ~= nil
            local bestScore = math.huge
            for _, plr in ipairs(Players:GetPlayers()) do
                if plr ~= LocalPlayer and not (teamCheck and plr.Team == LocalPlayer.Team) then
                    local part = pickAimPart(plr, cfgAim.part)
                    if part then
                        local pos = part.Position
                        local dist = (pos - camPos).Magnitude
                        if dist <= cfgAim.maxDistance then
                            local vel = part.AssemblyLinearVelocity
                            if vel.Magnitude > 300 then
                                vel = vel.Unit * 300
                            end
                            local predicted = pos + vel * cfgAim.prediction
                            local sp, onScreen = camera:WorldToViewportPoint(predicted)
                            if sp.Z > 0 and onScreen ~= false then
                                local dx, dy = sp.X - center.X, sp.Y - center.Y
                                local pix = math.sqrt(dx * dx + dy * dy)
                                if pix <= cfgAim.fov and (not cfgAim.wallCheck or isVisibleFrom(camPos, predicted, plr.Character)) then
                                    local score = pix + dist * 0.015
                                    if score < bestScore then
                                        bestScore = score
                                        targetPlayer, targetPart, aimPoint, screenPos = plr, part, predicted, sp
                                    end
                                end
                            end
                        end
                    end
                end
            end
        end

        Aim.hasTarget = targetPlayer ~= nil
        Aim.targetPlayer = targetPlayer
        Aim.targetPart = targetPart
        Aim.point = aimPoint

        if targetPlayer then
            local silent = cfgAim.silentAim and Aim.hookOk
            Aim.silentActive = silent
            if not silent then
                local origin = camera.CFrame.Position
                local desired = CFrame.lookAt(origin, aimPoint)
                local smoothing = math.clamp(cfgAim.smoothing, 0.01, 1)
                local alpha = 1 - (1 - smoothing) ^ (math.clamp(dt, 0, 0.1) * 60)
                camera.CFrame = camera.CFrame:Lerp(desired, alpha)
            end
            if cfgAim.triggerbot then
                if Aim.lastTriggerTarget ~= targetPlayer then
                    Aim.lastTriggerTarget = targetPlayer
                    Aim.lastTrigger = os.clock()
                    Aim.triggerFired = false
                elseif not Aim.triggerFired and os.clock() - Aim.lastTrigger >= math.max(cfgAim.triggerDelay, 0.02) then
                    Aim.triggerFired = true
                    if type(mouse1click) == "function" then
                        pcall(mouse1click)
                    end
                end
            else
                Aim.lastTriggerTarget = nil
                Aim.triggerFired = false
            end
        else
            Aim.silentActive = false
            Aim.lastTriggerTarget = nil
            Aim.triggerFired = false
        end

        if Aim.ring then
            if Aim.renderedFov ~= cfgAim.fov then
                Aim.renderedFov = cfgAim.fov
                local diameter = math.floor(cfgAim.fov * 2 + 0.5)
                Aim.ring.Size = UDim2.fromOffset(diameter, diameter)
            end
            Aim.ring.Visible = cfgAim.enabled and cfgAim.showFov
            if Aim.ringStroke then
                Aim.ringStroke.Color = active and COLORS.text or COLORS.muted
                Aim.ringStroke.Transparency = active and 0.35 or 0.6
            end
        end

        if Aim.line then
            if targetPlayer and cfgAim.showLine and screenPos then
                local center = camera.ViewportSize * 0.5
                local dx, dy = screenPos.X - center.X, screenPos.Y - center.Y
                local len = math.sqrt(dx * dx + dy * dy)
                Aim.line.Position = UDim2.fromOffset(center.X, center.Y)
                Aim.line.Size = UDim2.fromOffset(len, 1)
                Aim.line.Rotation = math.deg(math.atan2(dy, dx))
                Aim.line.Visible = true
            else
                Aim.line.Visible = false
            end
        end

        if Aim.label then
            if targetPlayer and cfgAim.showLabel and targetPart then
                local dist = (targetPart.Position - camera.CFrame.Position).Magnitude
                local silent = cfgAim.silentAim and Aim.hookOk
                Aim.label.Text = string.format("%s · %d studs%s", targetPlayer.DisplayName or targetPlayer.Name, math.floor(dist + 0.5), silent and " · silent" or "")
                Aim.label.Position = UDim2.new(0.5, 0, 0.5, math.floor(cfgAim.fov + 14))
                Aim.label.Visible = true
            else
                Aim.label.Visible = false
            end
        end
    end

    pcall(function()
        RunService:UnbindFromRenderStep(Aim.renderName)
    end)
    RunService:BindToRenderStep(Aim.renderName, Enum.RenderPriority.Camera.Value + 1, function(dt)
        if State.unloaded then
            return
        end
        local ok, err = pcall(Aim.Step, dt)
        if not ok and not Aim.warnedStep then
            Aim.warnedStep = true
            if Notify then
                Notify("Aimbot error: " .. tostring(err):sub(1, 70), "error")
            end
        end
    end)

    -- =====================================================================
    -- 7. UI TOOLKIT
    -- =====================================================================
    local function Create(className, props)
        local obj = Instance.new(className)
        local parent = nil
        for k, v in pairs(props or {}) do
            if k == "Parent" then
                parent = v
            else
                obj[k] = v
            end
        end
        if parent then
            obj.Parent = parent
        end
        return obj
    end

    local function CreateLabel(parent, props)
        local merged = {
            BackgroundTransparency = 1,
            BorderSizePixel = 0,
            Font = FONT_REG,
            TextColor3 = COLORS.text,
            TextSize = 12,
            TextXAlignment = Enum.TextXAlignment.Left,
            TextYAlignment = Enum.TextYAlignment.Center,
            Text = "",
            RichText = false,
        }
        for k, v in pairs(props or {}) do
            merged[k] = v
        end
        merged.Parent = parent
        return Create("TextLabel", merged)
    end

    local function tween(obj, duration, props)
        local t = TweenService:Create(obj, TweenInfo.new(duration, Enum.EasingStyle.Quad, Enum.EasingDirection.Out), props)
        t:Play()
        return t
    end

    local BUTTON_STYLES = {
        primary = { bg = Color3.fromRGB(244, 244, 247), hover = Color3.fromRGB(255, 255, 255), fg = Color3.fromRGB(10, 10, 12), stroke = nil },
        secondary = { bg = Color3.fromRGB(24, 24, 29), hover = Color3.fromRGB(35, 35, 42), fg = Color3.fromRGB(244, 244, 247), stroke = Color3.fromRGB(44, 44, 53) },
        ghost = { bg = Color3.fromRGB(18, 18, 22), hover = Color3.fromRGB(28, 28, 34), fg = Color3.fromRGB(244, 244, 247), stroke = nil },
        danger = { bg = Color3.fromRGB(44, 22, 25), hover = Color3.fromRGB(62, 28, 32), fg = Color3.fromRGB(255, 99, 99), stroke = Color3.fromRGB(86, 38, 44) },
    }

    local function CreateButton(parent, opts)
        local style = BUTTON_STYLES[opts.style or "secondary"] or BUTTON_STYLES.secondary
        local btn = Create("TextButton", {
            Parent = parent,
            AutoButtonColor = false,
            BackgroundColor3 = style.bg,
            BorderSizePixel = 0,
            Size = UDim2.fromOffset(opts.width or 110, opts.height or 30),
            Text = opts.text or "",
            Font = opts.font or FONT_MED,
            TextSize = opts.textSize or 12,
            TextColor3 = style.fg,
            TextXAlignment = opts.xAlign or Enum.TextXAlignment.Center,
            TextTruncate = Enum.TextTruncate.AtEnd,
            ZIndex = opts.zIndex or 3,
        })
        Create("UICorner", { Parent = btn, CornerRadius = UDim.new(0, opts.radius or 8) })
        if style.stroke then
            Create("UIStroke", { Parent = btn, Color = style.stroke, Thickness = 1, ApplyStrokeMode = Enum.ApplyStrokeMode.Border })
        end
        btn.MouseEnter:Connect(function()
            tween(btn, 0.12, { BackgroundColor3 = style.hover })
        end)
        btn.MouseLeave:Connect(function()
            tween(btn, 0.12, { BackgroundColor3 = style.bg })
        end)
        if opts.onClick then
            btn.MouseButton1Click:Connect(opts.onClick)
        end
        return btn
    end

    -- Toasts ---------------------------------------------------------------
    local TOAST_W, TOAST_H = 330, 34
    local activeToasts = {}

    local function layoutToasts()
        for i, toast in ipairs(activeToasts) do
            tween(toast, 0.15, { Position = UDim2.new(0.5, -TOAST_W / 2, 1, -18 - i * (TOAST_H + 6)) })
        end
    end

    Notify = function(text, kind)
        kind = kind or "info"
        if not State.toastLayer or State.unloaded then
            return
        end
        local accent = ({ ok = COLORS.ok, warn = COLORS.warn, error = COLORS.error })[kind] or COLORS.text
        local toast = Create("Frame", {
            Parent = State.toastLayer,
            AnchorPoint = Vector2.new(0, 0),
            Position = UDim2.new(0.5, -TOAST_W / 2, 1, -60),
            Size = UDim2.fromOffset(TOAST_W, TOAST_H),
            BackgroundColor3 = Color3.fromRGB(18, 18, 22),
            BackgroundTransparency = 1,
            BorderSizePixel = 0,
            ZIndex = 61,
        })
        Create("UICorner", { Parent = toast, CornerRadius = UDim.new(0, 10) })
        local stroke = Create("UIStroke", { Parent = toast, Color = COLORS.border, Thickness = 1, Transparency = 1 })
        local bar = Create("Frame", {
            Parent = toast,
            Position = UDim2.fromOffset(10, 9),
            Size = UDim2.fromOffset(3, 16),
            BackgroundColor3 = accent,
            BorderSizePixel = 0,
            BackgroundTransparency = 1,
            ZIndex = 62,
        })
        Create("UICorner", { Parent = bar, CornerRadius = UDim.new(1, 0) })
        local label = CreateLabel(toast, {
            Parent = toast,
            Position = UDim2.fromOffset(22, 0),
            Size = UDim2.new(1, -32, 1, 0),
            Text = tostring(text),
            TextSize = 12,
            TextColor3 = COLORS.text,
            ZIndex = 62,
            TextTruncate = Enum.TextTruncate.AtEnd,
        })
        label.TextTransparency = 1
        table.insert(activeToasts, 1, toast)
        while #activeToasts > 4 do
            local oldest = table.remove(activeToasts)
            if oldest then
                oldest:Destroy()
            end
        end
        tween(toast, 0.16, { BackgroundTransparency = 0.06 })
        tween(stroke, 0.16, { Transparency = 0 })
        tween(bar, 0.16, { BackgroundTransparency = 0 })
        tween(label, 0.16, { TextTransparency = 0 })
        layoutToasts()
        task.delay(3.2, function()
            if not toast.Parent then
                return
            end
            local idx = table.find(activeToasts, toast)
            if idx then
                table.remove(activeToasts, idx)
            end
            tween(toast, 0.18, { BackgroundTransparency = 1 })
            tween(stroke, 0.18, { Transparency = 1 })
            tween(bar, 0.18, { BackgroundTransparency = 1 })
            tween(label, 0.18, { TextTransparency = 1 })
            task.delay(0.22, function()
                if toast.Parent then
                    toast:Destroy()
                end
                layoutToasts()
            end)
        end)
    end

    -- Widgets --------------------------------------------------------------
    local function CreateToggle(parent, label, getValue, setValue, order, onChange)
        local row = Create("Frame", {
            Parent = parent,
            BackgroundTransparency = 1,
            Size = UDim2.new(1, 0, 0, 30),
            LayoutOrder = order or 0,
        })
        CreateLabel(row, { Parent = row, Text = label, Size = UDim2.new(1, -56, 1, 0), TextSize = 12 })
        local pill = Create("Frame", {
            Parent = row,
            AnchorPoint = Vector2.new(1, 0.5),
            Position = UDim2.new(1, 0, 0.5, 0),
            Size = UDim2.fromOffset(34, 18),
            BackgroundColor3 = COLORS.track,
            BorderSizePixel = 0,
        })
        Create("UICorner", { Parent = pill, CornerRadius = UDim.new(1, 0) })
        local knob = Create("Frame", {
            Parent = pill,
            AnchorPoint = Vector2.new(0, 0.5),
            Position = UDim2.new(0, 2, 0.5, 0),
            Size = UDim2.fromOffset(14, 14),
            BackgroundColor3 = COLORS.muted,
            BorderSizePixel = 0,
        })
        Create("UICorner", { Parent = knob, CornerRadius = UDim.new(1, 0) })

        local widget = { value = false }
        local function render(animate)
            local on = widget.value and true or false
            local knobPos = on and UDim2.new(1, -16, 0.5, 0) or UDim2.new(0, 2, 0.5, 0)
            local pillColor = on and COLORS.text or COLORS.track
            local knobColor = on and COLORS.ink or COLORS.muted
            if animate then
                tween(knob, 0.12, { Position = knobPos, BackgroundColor3 = knobColor })
                tween(pill, 0.12, { BackgroundColor3 = pillColor })
            else
                knob.Position = knobPos
                knob.BackgroundColor3 = knobColor
                pill.BackgroundColor3 = pillColor
            end
        end

        local hit = Create("TextButton", {
            Parent = row,
            BackgroundTransparency = 1,
            BorderSizePixel = 0,
            AutoButtonColor = false,
            Text = "",
            Size = UDim2.fromScale(1, 1),
            ZIndex = 4,
        })
        hit.MouseButton1Click:Connect(function()
            widget.value = not widget.value
            render(true)
            if setValue then
                setValue(widget.value)
            end
            if onChange then
                onChange(widget.value)
            end
        end)

        widget.value = getValue() and true or false
        render(false)
        widget.Set = function(value, silent)
            widget.value = value and true or false
            render(true)
            if not silent then
                if setValue then
                    setValue(widget.value)
                end
                if onChange then
                    onChange(widget.value)
                end
            end
        end
        table.insert(State.refresh, function()
            widget.value = getValue() and true or false
            render(false)
        end)
        return widget
    end

    local function CreateSlider(parent, label, min, max, step, getValue, setValue, format, order)
        local row = Create("Frame", {
            Parent = parent,
            BackgroundTransparency = 1,
            Size = UDim2.new(1, 0, 0, 40),
            LayoutOrder = order or 0,
        })
        CreateLabel(row, { Parent = row, Text = label, Size = UDim2.new(1, -76, 0, 18), Position = UDim2.fromOffset(0, 0), TextSize = 12 })
        local valueLabel = CreateLabel(row, {
            Parent = row,
            Text = "",
            Size = UDim2.fromOffset(76, 18),
            Position = UDim2.new(1, -76, 0, 0),
            TextXAlignment = Enum.TextXAlignment.Right,
            TextColor3 = COLORS.muted,
            TextSize = 11,
        })
        local trackBar = Create("Frame", {
            Parent = row,
            Position = UDim2.new(0, 0, 0, 28),
            Size = UDim2.new(1, 0, 0, 4),
            BackgroundColor3 = COLORS.track,
            BorderSizePixel = 0,
        })
        Create("UICorner", { Parent = trackBar, CornerRadius = UDim.new(1, 0) })
        local fill = Create("Frame", {
            Parent = trackBar,
            Size = UDim2.new(0, 0, 1, 0),
            BackgroundColor3 = COLORS.text,
            BorderSizePixel = 0,
        })
        Create("UICorner", { Parent = fill, CornerRadius = UDim.new(1, 0) })
        local knob = Create("Frame", {
            Parent = trackBar,
            AnchorPoint = Vector2.new(0.5, 0.5),
            Position = UDim2.new(0, 0, 0.5, 0),
            Size = UDim2.fromOffset(12, 12),
            BackgroundColor3 = COLORS.text,
            BorderSizePixel = 0,
            ZIndex = 2,
        })
        Create("UICorner", { Parent = knob, CornerRadius = UDim.new(1, 0) })

        local function quantize(value)
            local v = math.clamp(value, min, max)
            local n = math.floor((v - min) / step + 0.5)
            v = math.clamp(min + n * step, min, max)
            return math.floor(v * 1e6 + 0.5) / 1e6
        end

        local current = quantize(getValue())
        local function render()
            local t = (max > min) and ((current - min) / (max - min)) or 0
            t = math.clamp(t, 0, 1)
            fill.Size = UDim2.new(t, 0, 1, 0)
            knob.Position = UDim2.new(t, 0, 0.5, 0)
            valueLabel.Text = format and format(current) or tostring(current)
        end
        render()

        local dragging = false
        local function setFromX(absX)
            local x0 = trackBar.AbsolutePosition.X
            local w = math.max(trackBar.AbsoluteSize.X, 1)
            local t = math.clamp((absX - x0) / w, 0, 1)
            local v = quantize(min + t * (max - min))
            if v ~= current then
                current = v
                render()
                if setValue then
                    setValue(v)
                end
            end
        end

        local hit = Create("TextButton", {
            Parent = row,
            BackgroundTransparency = 1,
            BorderSizePixel = 0,
            AutoButtonColor = false,
            Text = "",
            Position = UDim2.new(0, 0, 0, 18),
            Size = UDim2.new(1, 0, 0, 22),
            ZIndex = 4,
        })
        hit.InputBegan:Connect(function(input)
            if input.UserInputType == Enum.UserInputType.MouseButton1 or input.UserInputType == Enum.UserInputType.Touch then
                dragging = true
                setFromX(input.Position.X)
            end
        end)
        hit.InputEnded:Connect(function(input)
            if input.UserInputType == Enum.UserInputType.MouseButton1 or input.UserInputType == Enum.UserInputType.Touch then
                dragging = false
            end
        end)
        track(UserInputService.InputChanged:Connect(function(input)
            if dragging and (input.UserInputType == Enum.UserInputType.MouseMovement or input.UserInputType == Enum.UserInputType.Touch) then
                setFromX(input.Position.X)
            end
        end))
        track(UserInputService.InputEnded:Connect(function(input)
            if input.UserInputType == Enum.UserInputType.MouseButton1 or input.UserInputType == Enum.UserInputType.Touch then
                dragging = false
            end
        end))

        table.insert(State.refresh, function()
            current = quantize(getValue())
            render()
        end)
        return { Refresh = render }
    end

    local function CreateCycle(parent, label, options, getValue, setValue, order)
        local row = Create("Frame", {
            Parent = parent,
            BackgroundTransparency = 1,
            Size = UDim2.new(1, 0, 0, 30),
            LayoutOrder = order or 0,
        })
        CreateLabel(row, { Parent = row, Text = label, Size = UDim2.new(1, -140, 1, 0), TextSize = 12 })
        local btn = CreateButton(row, { text = tostring(getValue()), width = 132, height = 24, textSize = 11 })
        btn.AnchorPoint = Vector2.new(1, 0.5)
        btn.Position = UDim2.new(1, 0, 0.5, 0)
        btn.MouseButton1Click:Connect(function()
            local cur = getValue()
            local idx = table.find(options, cur) or 0
            local nxt = options[(idx % #options) + 1]
            setValue(nxt)
            queueSave()
            btn.Text = tostring(nxt)
        end)
        table.insert(State.refresh, function()
            btn.Text = tostring(getValue())
        end)
        return btn
    end

    local function CreateKeybind(parent, label, getValue, setValue, order)
        local row = Create("Frame", {
            Parent = parent,
            BackgroundTransparency = 1,
            Size = UDim2.new(1, 0, 0, 30),
            LayoutOrder = order or 0,
        })
        CreateLabel(row, { Parent = row, Text = label, Size = UDim2.new(1, -140, 1, 0), TextSize = 12 })
        local btn = CreateButton(row, { text = tostring(getValue()), width = 132, height = 24, textSize = 11 })
        btn.AnchorPoint = Vector2.new(1, 0.5)
        btn.Position = UDim2.new(1, 0, 0.5, 0)
        btn.MouseButton1Click:Connect(function()
            if State.binding then
                local previous = State.binding
                previous.button.Text = previous.initialText
            end
            State.binding = {
                button = btn,
                initialText = tostring(getValue()),
                onPicked = function(keyName)
                    setValue(keyName)
                    queueSave()
                    RefreshWidgets()
                end,
            }
            btn.Text = "Press a key..."
        end)
        table.insert(State.refresh, function()
            if not (State.binding and State.binding.button == btn) then
                btn.Text = tostring(getValue())
            end
        end)
        return btn
    end

    -- =====================================================================
    -- 8. GAME LAUNCHING + FALLBACK
    -- =====================================================================
    local function resolveScriptBlox(entry)
        local query = (entry.match and entry.match[1]) or entry.name
        local body = httpGet("https://scriptblox.com/api/script/search?q=" .. HttpService:UrlEncode(query))
        local decoded = HttpService:JSONDecode(body)
        local scripts = decoded and decoded.result and decoded.result.scripts
        if type(scripts) ~= "table" or #scripts == 0 then
            error("no ScriptBlox script found for " .. entry.name)
        end
        local chosen = nil
        for _, script in ipairs(scripts) do
            local g = script.game
            local gid = (type(g) == "table") and g.gameId or nil
            if gid then
                for _, id in ipairs(entry.ids or {}) do
                    if gid == id then
                        chosen = script
                        break
                    end
                end
            end
            if chosen then
                break
            end
        end
        if not chosen then
            for _, script in ipairs(scripts) do
                if script.verified and script.keyless then
                    chosen = script
                    break
                end
            end
            for _, script in ipairs(scripts) do
                if not chosen and script.keyless then
                    chosen = script
                    break
                end
            end
            chosen = chosen or scripts[1]
        end
        if type(chosen.script) ~= "string" or chosen.script == "" then
            error("ScriptBlox returned an empty script for " .. entry.name)
        end
        return chosen.script
    end

    local function LaunchGame(entry, manual)
        if State.unloaded then
            return false
        end
        if type(entry) == "string" then
            entry = IndexBySlug[entry]
        end
        entry = entry or State.game
        if not entry then
            Notify("No game script is mapped for this experience", "warn")
            return false
        end
        local url = entry.url or State.cfg.loaderUrl
        local ok, err = pcall(function()
            local source
            if type(url) == "string" and url ~= "" then
                source = httpGet(url)
            else
                source = resolveScriptBlox(entry)
            end
            local chunk, compileErr = (loadstring or load)(source, "=aurion_hub_loader")
            if not chunk then
                error(compileErr or "script did not compile")
            end
            task.spawn(chunk)
        end)
        if ok then
            State.launched = entry
            Notify("Launching " .. entry.name .. " script", "ok")
        else
            local message = tostring(err):gsub("^.-:%d+: ", "")
            Notify("Launch failed: " .. message:sub(1, 74), "error")
        end
        if State.updateHome then
            State.updateHome()
        end
        return ok
    end

    local function EnableFallback(openTab)
        State.cfg.universalFallback = true
        State.cfg.aim.enabled = true
        Aim.toggled = false
        queueSave()
        RefreshWidgets()
        if openTab then
            ShowTab("aimbot")
        end
        local modeText
        if State.cfg.aim.mode == "Always" then
            modeText = "always on"
        elseif State.cfg.aim.mode == "Toggle" then
            modeText = "press " .. State.cfg.aim.key .. " to toggle"
        else
            modeText = "hold " .. State.cfg.aim.key .. " to lock"
        end
        Notify("Universal aimbot enabled — " .. modeText, "ok")
        if State.updateHome then
            State.updateHome()
        end
    end

    -- =====================================================================
    -- 9. HUB WINDOW
    -- =====================================================================
    RefreshWidgets = function()
        for _, fn in ipairs(State.refresh) do
            pcall(fn)
        end
    end

    local function BuildUI()
        local parent = nil
        if type(gethui) == "function" then
            local ok, hidden = pcall(gethui)
            if ok then
                parent = hidden
            end
        end
        if not parent and LocalPlayer then
            parent = LocalPlayer:FindFirstChildOfClass("PlayerGui")
        end
        if not parent then
            parent = game:GetService("CoreGui")
        end

        local screenGui = Create("ScreenGui", {
            Name = "AurionHub",
            IgnoreGuiInset = true,
            ResetOnSpawn = false,
            ZIndexBehavior = Enum.ZIndexBehavior.Sibling,
            DisplayOrder = 999999,
            Parent = parent,
        })
        if type(protect_gui) == "function" then
            pcall(protect_gui, screenGui)
        end
        if type(syn) == "table" and type(syn.protect_gui) == "function" then
            pcall(syn.protect_gui, screenGui)
        end
        State.screenGui = screenGui

        State.overlay = Create("Frame", {
            Name = "Overlay",
            Parent = screenGui,
            BackgroundTransparency = 1,
            Size = UDim2.fromScale(1, 1),
            ZIndex = 5,
        })
        State.toastLayer = Create("Frame", {
            Name = "Toasts",
            Parent = screenGui,
            BackgroundTransparency = 1,
            Size = UDim2.fromScale(1, 1),
            ZIndex = 60,
        })

        -- Aimbot visuals (FOV ring, target tracer, target label)
        local ring = Create("Frame", {
            Parent = State.overlay,
            AnchorPoint = Vector2.new(0.5, 0.5),
            Position = UDim2.fromScale(0.5, 0.5),
            Size = UDim2.fromOffset(280, 280),
            BackgroundTransparency = 1,
            BorderSizePixel = 0,
            Visible = false,
            ZIndex = 6,
        })
        Create("UICorner", { Parent = ring, CornerRadius = UDim.new(1, 0) })
        local ringStroke = Create("UIStroke", {
            Parent = ring,
            Color = COLORS.text,
            Thickness = 1.5,
            Transparency = 0.35,
            ApplyStrokeMode = Enum.ApplyStrokeMode.Border,
        })
        local line = Create("Frame", {
            Parent = State.overlay,
            AnchorPoint = Vector2.new(0, 0.5),
            Position = UDim2.fromScale(0.5, 0.5),
            Size = UDim2.fromOffset(0, 1),
            BackgroundColor3 = COLORS.text,
            BackgroundTransparency = 0.55,
            BorderSizePixel = 0,
            Visible = false,
            ZIndex = 6,
        })
        local targetLabel = CreateLabel(State.overlay, {
            AnchorPoint = Vector2.new(0.5, 0),
            Position = UDim2.new(0.5, 0, 0.5, 154),
            Size = UDim2.fromOffset(320, 16),
            TextXAlignment = Enum.TextXAlignment.Center,
            TextSize = 11,
            Font = FONT_MED,
            Visible = false,
            ZIndex = 7,
        })
        Aim.ring, Aim.ringStroke, Aim.line, Aim.label = ring, ringStroke, line, targetLabel

        -- Floating pill (shown while the window is hidden)
        local pill = CreateButton(screenGui, {
            text = "M",
            width = 34,
            height = 34,
            style = "primary",
            radius = 10,
            textSize = 14,
            font = FONT_BOLD,
            zIndex = 40,
            onClick = function()
                SetMenuVisible(true)
            end,
        })
        pill.Name = "AurionPill"
        pill.Position = UDim2.fromOffset(12, 56)
        pill.Visible = false
        State.pill = pill

        -- Touch aim button (mobile)
        if UserInputService.TouchEnabled then
            local touchAim = CreateButton(screenGui, {
                text = "AIM",
                width = 64,
                height = 40,
                style = "secondary",
                radius = 12,
                textSize = 12,
                zIndex = 40,
            })
            touchAim.Name = "TouchAim"
            touchAim.AnchorPoint = Vector2.new(1, 1)
            touchAim.Position = UDim2.new(1, -22, 1, -24)
            touchAim.InputBegan:Connect(function(input)
                if input.UserInputType == Enum.UserInputType.Touch or input.UserInputType == Enum.UserInputType.MouseButton1 then
                    if State.cfg.aim.mode == "Toggle" then
                        Aim.toggled = not Aim.toggled
                        tween(touchAim, 0.1, { BackgroundColor3 = Aim.toggled and COLORS.raised or BUTTON_STYLES.secondary.bg })
                    else
                        Aim.held = true
                    end
                end
            end)
            touchAim.InputEnded:Connect(function(input)
                if input.UserInputType == Enum.UserInputType.Touch or input.UserInputType == Enum.UserInputType.MouseButton1 then
                    Aim.held = false
                end
            end)
            State.touchAim = touchAim
        end

        -- Window ------------------------------------------------------------
        local WIN_W, WIN_H = CONFIG.WindowW, CONFIG.WindowH
        local TITLE_H, SIDEBAR_W = 46, 142
        local CONTENT_X, CONTENT_Y = 154, 54
        local CONTENT_W, CONTENT_H = WIN_W - CONTENT_X - 16, WIN_H - CONTENT_Y - 34

        local window = Create("Frame", {
            Name = "Window",
            Parent = screenGui,
            AnchorPoint = Vector2.new(0.5, 0.5),
            Position = UDim2.fromScale(0.5, 0.5),
            Size = UDim2.fromOffset(WIN_W, WIN_H),
            BackgroundColor3 = COLORS.window,
            BackgroundTransparency = 0.02,
            BorderSizePixel = 0,
            ClipsDescendants = true,
            ZIndex = 10,
        })
        State.window = window
        Create("UICorner", { Parent = window, CornerRadius = UDim.new(0, 16) })
        Create("UIStroke", {
            Parent = window,
            Color = COLORS.border,
            Thickness = 1,
            Transparency = 0.1,
            ApplyStrokeMode = Enum.ApplyStrokeMode.Border,
        })
        local uiScale = Create("UIScale", { Parent = window, Scale = 1 })
        State.uiScale = uiScale

        local function updateScale()
            local camera = Workspace.CurrentCamera
            local vp = camera and camera.ViewportSize or Vector2.new(1280, 720)
            uiScale.Scale = math.clamp(math.min(vp.X / 760, vp.Y / 520), 0.55, 1)
        end
        updateScale()
        local function bindCameraScale()
            local camera = Workspace.CurrentCamera
            if camera then
                track(camera:GetPropertyChangedSignal("ViewportSize"):Connect(updateScale))
            end
            updateScale()
        end
        bindCameraScale()
        track(Workspace:GetPropertyChangedSignal("CurrentCamera"):Connect(bindCameraScale))

        -- Title bar -----------------------------------------------------------
        local titleBar = Create("Frame", {
            Name = "TitleBar",
            Parent = window,
            BackgroundTransparency = 1,
            Size = UDim2.new(1, 0, 0, TITLE_H),
            ZIndex = 12,
            Active = true,
        })
        local logo = Create("Frame", {
            Parent = titleBar,
            Position = UDim2.fromOffset(14, 11),
            Size = UDim2.fromOffset(24, 24),
            BackgroundColor3 = COLORS.text,
            BorderSizePixel = 0,
            ZIndex = 13,
        })
        Create("UICorner", { Parent = logo, CornerRadius = UDim.new(0, 7) })
        CreateLabel(logo, {
            Parent = logo,
            Text = "M",
            Font = FONT_BOLD,
            TextColor3 = COLORS.ink,
            TextSize = 14,
            Size = UDim2.fromScale(1, 1),
            TextXAlignment = Enum.TextXAlignment.Center,
            ZIndex = 14,
        })
        CreateLabel(titleBar, {
            Parent = titleBar,
            Text = "AURION V1",
            Font = FONT_BOLD,
            TextSize = 13,
            Position = UDim2.fromOffset(46, 11),
            Size = UDim2.fromOffset(62, 24),
            ZIndex = 13,
        })
        CreateLabel(titleBar, {
            Parent = titleBar,
            Text = "HUB",
            Font = FONT_MED,
            TextSize = 11,
            TextColor3 = COLORS.muted,
            Position = UDim2.fromOffset(108, 12),
            Size = UDim2.fromOffset(36, 22),
            ZIndex = 13,
        })
        local versionChip = Create("Frame", {
            Parent = titleBar,
            Position = UDim2.fromOffset(144, 14),
            Size = UDim2.fromOffset(46, 18),
            BackgroundColor3 = COLORS.panel2,
            BorderSizePixel = 0,
            ZIndex = 13,
        })
        Create("UICorner", { Parent = versionChip, CornerRadius = UDim.new(1, 0) })
        CreateLabel(versionChip, {
            Parent = versionChip,
            Text = "v" .. CONFIG.Version,
            TextSize = 10,
            TextColor3 = COLORS.muted,
            Size = UDim2.fromScale(1, 1),
            TextXAlignment = Enum.TextXAlignment.Center,
            ZIndex = 14,
        })

        local hideBtn = CreateButton(titleBar, {
            text = "×",
            width = 26,
            height = 26,
            style = "ghost",
            textSize = 15,
            radius = 7,
            zIndex = 14,
            onClick = function()
                SetMenuVisible(false)
            end,
        })
        hideBtn.AnchorPoint = Vector2.new(1, 0)
        hideBtn.Position = UDim2.new(1, -12, 0, 10)

        local dragging, dragStart, dragOrigin = false, nil, nil
        titleBar.InputBegan:Connect(function(input)
            if input.UserInputType == Enum.UserInputType.MouseButton1 or input.UserInputType == Enum.UserInputType.Touch then
                dragging = true
                dragStart = input.Position
                dragOrigin = window.Position
            end
        end)
        track(UserInputService.InputChanged:Connect(function(input)
            if dragging and dragStart and (input.UserInputType == Enum.UserInputType.MouseMovement or input.UserInputType == Enum.UserInputType.Touch) then
                local delta = input.Position - dragStart
                window.Position = UDim2.new(
                    dragOrigin.X.Scale,
                    dragOrigin.X.Offset + delta.X,
                    dragOrigin.Y.Scale,
                    dragOrigin.Y.Offset + delta.Y
                )
            end
        end))
        track(UserInputService.InputEnded:Connect(function(input)
            if input.UserInputType == Enum.UserInputType.MouseButton1 or input.UserInputType == Enum.UserInputType.Touch then
                dragging = false
            end
        end))

        -- Sidebar ---------------------------------------------------------
        Create("Frame", {
            Parent = window,
            BackgroundColor3 = COLORS.border,
            BorderSizePixel = 0,
            Position = UDim2.fromOffset(0, TITLE_H),
            Size = UDim2.new(1, 0, 0, 1),
            BackgroundTransparency = 0.55,
            ZIndex = 11,
        })
        Create("Frame", {
            Parent = window,
            BackgroundColor3 = COLORS.border,
            BorderSizePixel = 0,
            Position = UDim2.fromOffset(SIDEBAR_W, TITLE_H + 12),
            Size = UDim2.new(0, 1, 1, -(TITLE_H + 52)),
            BackgroundTransparency = 0.6,
            ZIndex = 11,
        })
        local sidebar = Create("Frame", {
            Parent = window,
            BackgroundTransparency = 1,
            Position = UDim2.fromOffset(0, TITLE_H),
            Size = UDim2.fromOffset(SIDEBAR_W, WIN_H - TITLE_H),
            ZIndex = 12,
        })
        CreateLabel(sidebar, {
            Parent = sidebar,
            Text = "NAVIGATE",
            Font = FONT_MED,
            TextSize = 9,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(20, 16),
            Size = UDim2.fromOffset(100, 12),
            ZIndex = 13,
        })

        local tabDefs = {
            { key = "home", label = "Home" },
            { key = "games", label = "Games" },
            { key = "aimbot", label = "Aimbot" },
            { key = "settings", label = "Settings" },
        }
        local tabs = State.tabs
        local navItems = State.navItems
        for i, def in ipairs(tabDefs) do
            local btn = Create("TextButton", {
                Parent = sidebar,
                AutoButtonColor = false,
                BackgroundColor3 = COLORS.panel2,
                BackgroundTransparency = 1,
                BorderSizePixel = 0,
                Position = UDim2.fromOffset(10, 38 + (i - 1) * 38),
                Size = UDim2.fromOffset(SIDEBAR_W - 20, 34),
                Text = def.label,
                Font = FONT_MED,
                TextSize = 12,
                TextColor3 = COLORS.muted,
                TextXAlignment = Enum.TextXAlignment.Left,
                TextTruncate = Enum.TextTruncate.None,
                ZIndex = 13,
            })
            Create("UICorner", { Parent = btn, CornerRadius = UDim.new(0, 8) })
            Create("UIPadding", { Parent = btn, PaddingLeft = UDim.new(0, 14) })
            local bar = Create("Frame", {
                Parent = btn,
                AnchorPoint = Vector2.new(0, 0.5),
                Position = UDim2.new(0, -10, 0.5, 0),
                Size = UDim2.fromOffset(3, 16),
                BackgroundColor3 = COLORS.text,
                BorderSizePixel = 0,
                Visible = false,
                ZIndex = 14,
            })
            Create("UICorner", { Parent = bar, CornerRadius = UDim.new(1, 0) })
            btn.MouseEnter:Connect(function()
                if State.currentTab ~= def.key then
                    btn.TextColor3 = COLORS.text
                end
            end)
            btn.MouseLeave:Connect(function()
                if State.currentTab ~= def.key then
                    btn.TextColor3 = COLORS.muted
                end
            end)
            btn.MouseButton1Click:Connect(function()
                ShowTab(def.key)
            end)
            navItems[def.key] = { button = btn, bar = bar }
        end

        State.footerKey = CreateLabel(sidebar, {
            Parent = sidebar,
            Text = State.cfg.menuKey .. "  ·  menu",
            Font = FONT_MED,
            TextSize = 10,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(20, WIN_H - TITLE_H - 30),
            Size = UDim2.fromOffset(SIDEBAR_W - 24, 14),
            ZIndex = 13,
        })
        State.footerLeft = CreateLabel(window, {
            Parent = window,
            Text = "",
            TextSize = 10,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(CONTENT_X, WIN_H - 24),
            Size = UDim2.new(1, -CONTENT_X - 16, 0, 14),
            ZIndex = 13,
        })

        for _, def in ipairs(tabDefs) do
            tabs[def.key] = Create("Frame", {
                Name = "Tab_" .. def.key,
                Parent = window,
                BackgroundTransparency = 1,
                Position = UDim2.fromOffset(CONTENT_X, CONTENT_Y),
                Size = UDim2.fromOffset(CONTENT_W, CONTENT_H),
                ZIndex = 12,
                Visible = false,
            })
        end

        -- HOME TAB ----------------------------------------------------------
        local home = tabs.home
        CreateLabel(home, {
            Parent = home,
            Text = "DETECTED EXPERIENCE",
            Font = FONT_MED,
            TextSize = 9,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(0, 0),
            Size = UDim2.fromOffset(300, 12),
            ZIndex = 13,
        })
        local homeName = CreateLabel(home, {
            Parent = home,
            Text = "...",
            Font = FONT_BOLD,
            TextSize = 24,
            Position = UDim2.fromOffset(0, 14),
            Size = UDim2.fromOffset(CONTENT_W, 34),
            TextTruncate = Enum.TextTruncate.AtEnd,
            ZIndex = 13,
        })
        local homeIds = CreateLabel(home, {
            Parent = home,
            Text = "",
            TextSize = 11,
            TextColor3 = COLORS.muted,
            Position = UDim2.fromOffset(0, 50),
            Size = UDim2.fromOffset(CONTENT_W, 16),
            ZIndex = 13,
        })

        local homeCard = Create("Frame", {
            Parent = home,
            Position = UDim2.fromOffset(0, 78),
            Size = UDim2.fromOffset(CONTENT_W, 118),
            BackgroundColor3 = COLORS.panel,
            BorderSizePixel = 0,
            ZIndex = 13,
        })
        Create("UICorner", { Parent = homeCard, CornerRadius = UDim.new(0, 12) })
        Create("UIStroke", {
            Parent = homeCard,
            Color = COLORS.border,
            Thickness = 1,
            Transparency = 0.25,
            ApplyStrokeMode = Enum.ApplyStrokeMode.Border,
        })
        local statusDot = Create("Frame", {
            Parent = homeCard,
            Position = UDim2.fromOffset(16, 18),
            Size = UDim2.fromOffset(8, 8),
            BackgroundColor3 = COLORS.ok,
            BorderSizePixel = 0,
            ZIndex = 14,
        })
        Create("UICorner", { Parent = statusDot, CornerRadius = UDim.new(1, 0) })
        local statusTitle = CreateLabel(homeCard, {
            Parent = homeCard,
            Text = "",
            Font = FONT_MED,
            TextSize = 13,
            Position = UDim2.fromOffset(32, 11),
            Size = UDim2.new(1, -48, 0, 22),
            ZIndex = 14,
        })
        local statusSub = CreateLabel(homeCard, {
            Parent = homeCard,
            Text = "",
            TextSize = 11,
            TextColor3 = COLORS.muted,
            Position = UDim2.fromOffset(16, 38),
            Size = UDim2.new(1, -32, 0, 32),
            TextWrapped = true,
            TextYAlignment = Enum.TextYAlignment.Top,
            ZIndex = 14,
        })
        local actionBtn = CreateButton(homeCard, {
            text = "Launch script",
            width = 126,
            height = 28,
            style = "primary",
            textSize = 11,
            zIndex = 14,
            onClick = function()
                if State.game then
                    LaunchGame(State.game, true)
                else
                    EnableFallback(true)
                end
            end,
        })
        actionBtn.Position = UDim2.fromOffset(14, 78)
        local secondaryBtn = CreateButton(homeCard, {
            text = "Aimbot settings",
            width = 126,
            height = 28,
            style = "secondary",
            textSize = 11,
            zIndex = 14,
            onClick = function()
                if State.game then
                    ShowTab("aimbot")
                else
                    ShowTab("games")
                end
            end,
        })
        secondaryBtn.Position = UDim2.fromOffset(148, 78)

        local tileW = math.floor((CONTENT_W - 10) / 2)
        local function createTile(x, caption)
            local tile = Create("Frame", {
                Parent = home,
                Position = UDim2.fromOffset(x, 208),
                Size = UDim2.fromOffset(tileW, 66),
                BackgroundColor3 = COLORS.panel,
                BorderSizePixel = 0,
                ZIndex = 13,
            })
            Create("UICorner", { Parent = tile, CornerRadius = UDim.new(0, 12) })
            Create("UIStroke", {
                Parent = tile,
                Color = COLORS.border,
                Thickness = 1,
                Transparency = 0.25,
                ApplyStrokeMode = Enum.ApplyStrokeMode.Border,
            })
            CreateLabel(tile, {
                Parent = tile,
                Text = caption,
                Font = FONT_MED,
                TextSize = 9,
                TextColor3 = COLORS.faint,
                Position = UDim2.fromOffset(14, 12),
                Size = UDim2.new(1, -28, 0, 12),
                ZIndex = 14,
            })
            return CreateLabel(tile, {
                Parent = tile,
                Text = "",
                Font = FONT_MED,
                TextSize = 18,
                Position = UDim2.fromOffset(14, 30),
                Size = UDim2.new(1, -28, 0, 24),
                ZIndex = 14,
            })
        end
        local tileGames = createTile(0, "GAMES MAPPED")
        local tileFallback = createTile(tileW + 10, "UNIVERSAL FALLBACK")
        tileGames.Text = tostring(#GAMES)

        CreateLabel(home, {
            Parent = home,
            Text = "Auto-detects by PlaceId and UniverseId. Mapped games launch their script; anything else arms the universal aimbot.",
            TextSize = 11,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(0, 288),
            Size = UDim2.new(1, 0, 0, 32),
            TextWrapped = true,
            TextYAlignment = Enum.TextYAlignment.Top,
            ZIndex = 13,
        })

        -- GAMES TAB ---------------------------------------------------------
        local games = tabs.games
        local searchBox = Create("TextBox", {
            Parent = games,
            BackgroundColor3 = COLORS.panel,
            BorderSizePixel = 0,
            ClearTextOnFocus = false,
            PlaceholderText = "Search games...",
            PlaceholderColor3 = COLORS.faint,
            Font = FONT_REG,
            TextSize = 12,
            TextColor3 = COLORS.text,
            TextXAlignment = Enum.TextXAlignment.Left,
            Text = "",
            Position = UDim2.fromOffset(0, 0),
            Size = UDim2.new(1, -64, 0, 32),
            ZIndex = 13,
        })
        Create("UICorner", { Parent = searchBox, CornerRadius = UDim.new(0, 9) })
        Create("UIStroke", {
            Parent = searchBox,
            Color = COLORS.border,
            Thickness = 1,
            Transparency = 0.2,
            ApplyStrokeMode = Enum.ApplyStrokeMode.Border,
        })
        Create("UIPadding", { Parent = searchBox, PaddingLeft = UDim.new(0, 12), PaddingRight = UDim.new(0, 12) })
        local countLabel = CreateLabel(games, {
            Parent = games,
            Text = #GAMES .. " games",
            TextSize = 11,
            TextColor3 = COLORS.muted,
            Position = UDim2.new(1, -56, 0, 0),
            Size = UDim2.fromOffset(56, 32),
            TextXAlignment = Enum.TextXAlignment.Right,
            ZIndex = 13,
        })

        local list = Create("ScrollingFrame", {
            Parent = games,
            BackgroundTransparency = 1,
            BorderSizePixel = 0,
            Position = UDim2.fromOffset(0, 42),
            Size = UDim2.new(1, 0, 1, -42),
            CanvasSize = UDim2.new(0, 0, 0, 0),
            AutomaticCanvasSize = Enum.AutomaticSize.Y,
            ScrollBarThickness = 3,
            ScrollBarImageColor3 = COLORS.border,
            ScrollingDirection = Enum.ScrollingDirection.Y,
            ZIndex = 13,
        })
        Create("UIListLayout", {
            Parent = list,
            SortOrder = Enum.SortOrder.LayoutOrder,
            Padding = UDim.new(0, 6),
        })

        local rows = {}
        for index, entry in ipairs(GAMES) do
            local row = Create("Frame", {
                Parent = list,
                BackgroundColor3 = COLORS.panel,
                BorderSizePixel = 0,
                Size = UDim2.new(1, -8, 0, 42),
                LayoutOrder = index,
                ZIndex = 14,
            })
            Create("UICorner", { Parent = row, CornerRadius = UDim.new(0, 10) })
            Create("UIStroke", {
                Parent = row,
                Color = COLORS.border,
                Thickness = 1,
                Transparency = 0.4,
                ApplyStrokeMode = Enum.ApplyStrokeMode.Border,
            })
            local dot = Create("Frame", {
                Parent = row,
                Position = UDim2.fromOffset(12, 16),
                Size = UDim2.fromOffset(10, 10),
                BackgroundColor3 = entry._color,
                BorderSizePixel = 0,
                ZIndex = 15,
            })
            Create("UICorner", { Parent = dot, CornerRadius = UDim.new(1, 0) })
            CreateLabel(row, {
                Parent = row,
                Text = entry.name,
                Font = FONT_MED,
                TextSize = 12,
                Position = UDim2.fromOffset(32, 5),
                Size = UDim2.new(1, -168, 0, 18),
                TextTruncate = Enum.TextTruncate.AtEnd,
                ZIndex = 15,
            })
            CreateLabel(row, {
                Parent = row,
                Text = entry.tag .. "  ·  " .. tostring(entry.ids[1]),
                TextSize = 10,
                TextColor3 = COLORS.muted,
                Position = UDim2.fromOffset(32, 22),
                Size = UDim2.new(1, -168, 0, 14),
                ZIndex = 15,
            })
            local badge = Create("Frame", {
                Parent = row,
                AnchorPoint = Vector2.new(1, 0.5),
                Position = UDim2.new(1, -74, 0.5, 0),
                Size = UDim2.fromOffset(54, 18),
                BackgroundColor3 = COLORS.ok,
                BorderSizePixel = 0,
                Visible = false,
                ZIndex = 15,
            })
            Create("UICorner", { Parent = badge, CornerRadius = UDim.new(1, 0) })
            CreateLabel(badge, {
                Parent = badge,
                Text = "DETECTED",
                Font = FONT_BOLD,
                TextSize = 8,
                TextColor3 = COLORS.ink,
                Size = UDim2.fromScale(1, 1),
                TextXAlignment = Enum.TextXAlignment.Center,
                ZIndex = 16,
            })
            local runBtn = CreateButton(row, {
                text = "Run",
                width = 54,
                height = 24,
                style = "secondary",
                textSize = 11,
                radius = 7,
                zIndex = 16,
                onClick = function()
                    LaunchGame(entry, true)
                end,
            })
            runBtn.AnchorPoint = Vector2.new(1, 0.5)
            runBtn.Position = UDim2.new(1, -10, 0.5, 0)
            rows[index] = { entry = entry, row = row, badge = badge }
        end

        local function filterRows()
            local query = normalizeName(searchBox.Text)
            local shown = 0
            for _, item in ipairs(rows) do
                local entry = item.entry
                local haystack = normalizeName(entry.name .. " " .. entry.tag .. " " .. entry.id)
                local visible = query == "" or haystack:find(query, 1, true) ~= nil
                item.row.Visible = visible
                if visible then
                    shown = shown + 1
                end
            end
            countLabel.Text = (shown == #GAMES) and (#GAMES .. " games") or (shown .. " / " .. #GAMES)
        end
        searchBox:GetPropertyChangedSignal("Text"):Connect(filterRows)
        filterRows()

        -- AIMBOT TAB --------------------------------------------------------
        local aimTab = tabs.aimbot
        local function makeColumn(parent, x, width)
            local col = Create("Frame", {
                Parent = parent,
                BackgroundTransparency = 1,
                Position = UDim2.fromOffset(x, 0),
                Size = UDim2.fromOffset(width, CONTENT_H),
                ZIndex = 13,
            })
            Create("UIListLayout", {
                Parent = col,
                SortOrder = Enum.SortOrder.LayoutOrder,
                Padding = UDim.new(0, 4),
            })
            return col
        end

        local function columnHeader(col, text, order)
            local holder = Create("Frame", {
                Parent = col,
                BackgroundTransparency = 1,
                Size = UDim2.new(1, 0, 0, 16),
                LayoutOrder = order or 0,
                ZIndex = 13,
            })
            CreateLabel(holder, {
                Parent = holder,
                Text = text,
                Font = FONT_MED,
                TextSize = 9,
                TextColor3 = COLORS.faint,
                Size = UDim2.fromScale(1, 1),
                ZIndex = 14,
            })
            return holder
        end

        local aimLeft = makeColumn(aimTab, 0, 234)
        columnHeader(aimLeft, "TARGETING", 0)
        CreateToggle(aimLeft, "Aimbot enabled", function()
            return State.cfg.aim.enabled
        end, function(v)
            State.cfg.aim.enabled = v
            if not v then
                Aim.held = false
                Aim.toggled = false
            end
            queueSave()
            if State.updateHome then
                State.updateHome()
            end
        end, 1)
        CreateCycle(aimLeft, "Activation", AIM_MODES, function()
            return State.cfg.aim.mode
        end, function(v)
            State.cfg.aim.mode = v
            Aim.held = false
            Aim.toggled = false
            queueSave()
            if State.updateHome then
                State.updateHome()
            end
        end, 2)
        CreateKeybind(aimLeft, "Aim key", function()
            return State.cfg.aim.key
        end, function(v)
            State.cfg.aim.key = v
            queueSave()
        end, 3)
        CreateCycle(aimLeft, "Target part", AIM_PARTS, function()
            return State.cfg.aim.part
        end, function(v)
            State.cfg.aim.part = v
            queueSave()
        end, 4)
        CreateToggle(aimLeft, "Team check", function()
            return State.cfg.aim.teamCheck
        end, function(v)
            State.cfg.aim.teamCheck = v
            queueSave()
        end, 5)
        CreateToggle(aimLeft, "Wall check", function()
            return State.cfg.aim.wallCheck
        end, function(v)
            State.cfg.aim.wallCheck = v
            queueSave()
        end, 6)
        CreateToggle(aimLeft, "Show FOV ring", function()
            return State.cfg.aim.showFov
        end, function(v)
            State.cfg.aim.showFov = v
            queueSave()
        end, 7)
        CreateToggle(aimLeft, "Show target line", function()
            return State.cfg.aim.showLine
        end, function(v)
            State.cfg.aim.showLine = v
            queueSave()
        end, 8)
        CreateToggle(aimLeft, "Show target label", function()
            return State.cfg.aim.showLabel
        end, function(v)
            State.cfg.aim.showLabel = v
            queueSave()
        end, 9)

        local aimRight = makeColumn(aimTab, 248, 242)
        columnHeader(aimRight, "ACCURACY & TRIGGER", 0)
        CreateSlider(aimRight, "Field of view", 20, 600, 5, function()
            return State.cfg.aim.fov
        end, function(v)
            State.cfg.aim.fov = v
            queueSave()
        end, function(v)
            return string.format("%d px", math.floor(v + 0.5))
        end, 1)
        CreateSlider(aimRight, "Smoothing", 0.05, 1, 0.01, function()
            return State.cfg.aim.smoothing
        end, function(v)
            State.cfg.aim.smoothing = v
            queueSave()
        end, function(v)
            return string.format("%.2f", v)
        end, 2)
        CreateSlider(aimRight, "Max distance", 50, 2000, 10, function()
            return State.cfg.aim.maxDistance
        end, function(v)
            State.cfg.aim.maxDistance = v
            queueSave()
        end, function(v)
            return string.format("%d st", math.floor(v + 0.5))
        end, 3)
        CreateSlider(aimRight, "Prediction", 0, 0.5, 0.01, function()
            return State.cfg.aim.prediction
        end, function(v)
            State.cfg.aim.prediction = v
            queueSave()
        end, function(v)
            return string.format("%.2fs", v)
        end, 4)
        CreateToggle(aimRight, "Silent aim", function()
            return State.cfg.aim.silentAim
        end, function(v)
            State.cfg.aim.silentAim = v
            queueSave()
        end, 5, function(on)
            if on and not Aim.EnsureHook() then
                Notify("Silent aim hook is unavailable here — using camera lock", "warn")
            end
        end)
        CreateToggle(aimRight, "Triggerbot", function()
            return State.cfg.aim.triggerbot
        end, function(v)
            State.cfg.aim.triggerbot = v
            Aim.lastTriggerTarget = nil
            Aim.triggerFired = false
            queueSave()
        end, 6)
        CreateSlider(aimRight, "Trigger delay", 0.02, 0.5, 0.01, function()
            return State.cfg.aim.triggerDelay
        end, function(v)
            State.cfg.aim.triggerDelay = v
            queueSave()
        end, function(v)
            return string.format("%.2fs", v)
        end, 7)

        -- SETTINGS TAB ------------------------------------------------------
        local settingsTab = tabs.settings
        local setCol = makeColumn(settingsTab, 0, 300)
        columnHeader(setCol, "BEHAVIOUR", 0)
        CreateToggle(setCol, "Auto-launch game script", function()
            return State.cfg.autoLaunch
        end, function(v)
            State.cfg.autoLaunch = v
            queueSave()
        end, 1, function(on)
            if on then
                scheduleAutoLaunch()
            end
        end)
        CreateToggle(setCol, "Universal fallback", function()
            return State.cfg.universalFallback
        end, function(v)
            State.cfg.universalFallback = v
            queueSave()
            if State.updateHome then
                State.updateHome()
            end
        end, 2, function(on)
            if on and not State.game then
                Notify("Universal fallback will arm on unmapped games", "ok")
            end
        end)
        CreateKeybind(setCol, "Menu key", function()
            return State.cfg.menuKey
        end, function(v)
            State.cfg.menuKey = v
            if State.footerKey then
                State.footerKey.Text = v .. "  ·  menu"
            end
            queueSave()
        end, 3)
        local btnRow = Create("Frame", {
            Parent = setCol,
            BackgroundTransparency = 1,
            Size = UDim2.new(1, 0, 0, 34),
            LayoutOrder = 4,
            ZIndex = 13,
        })
        local saveBtn = CreateButton(btnRow, {
            text = "Save settings",
            width = 140,
            height = 28,
            style = "primary",
            textSize = 11,
            zIndex = 14,
            onClick = function()
                saveSettings()
                Notify("Settings saved", "ok")
            end,
        })
        saveBtn.Position = UDim2.fromOffset(0, 1)
        local resetBtn = CreateButton(btnRow, {
            text = "Reset defaults",
            width = 140,
            height = 28,
            style = "danger",
            textSize = 11,
            zIndex = 14,
            onClick = function()
                State.cfg = deepCopy(DEFAULTS)
                sanitizeCfg()
                Aim.held = false
                Aim.toggled = false
                Aim.lastTriggerTarget = nil
                Aim.triggerFired = false
                saveSettings()
                RefreshWidgets()
                if State.updateHome then
                    State.updateHome()
                end
                Notify("Defaults restored", "ok")
            end,
        })
        resetBtn.Position = UDim2.fromOffset(150, 1)

        local info = Create("Frame", {
            Parent = settingsTab,
            Position = UDim2.fromOffset(314, 0),
            Size = UDim2.fromOffset(CONTENT_W - 314, CONTENT_H),
            BackgroundColor3 = COLORS.panel,
            BorderSizePixel = 0,
            ZIndex = 13,
        })
        Create("UICorner", { Parent = info, CornerRadius = UDim.new(0, 12) })
        Create("UIStroke", {
            Parent = info,
            Color = COLORS.border,
            Thickness = 1,
            Transparency = 0.25,
            ApplyStrokeMode = Enum.ApplyStrokeMode.Border,
        })
        CreateLabel(info, {
            Parent = info,
            Text = "ABOUT",
            Font = FONT_MED,
            TextSize = 9,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(14, 14),
            Size = UDim2.new(1, -28, 0, 12),
            ZIndex = 14,
        })
        CreateLabel(info, {
            Parent = info,
            Text = CONFIG.Name,
            Font = FONT_BOLD,
            TextSize = 20,
            Position = UDim2.fromOffset(14, 28),
            Size = UDim2.new(1, -28, 0, 24),
            ZIndex = 14,
        })
        CreateLabel(info, {
            Parent = info,
            Text = "v" .. CONFIG.Version .. "  ·  single-file hub",
            TextSize = 10,
            TextColor3 = COLORS.muted,
            Position = UDim2.fromOffset(14, 54),
            Size = UDim2.new(1, -28, 0, 14),
            ZIndex = 14,
        })
        Create("Frame", {
            Parent = info,
            Position = UDim2.fromOffset(14, 78),
            Size = UDim2.new(1, -28, 0, 1),
            BackgroundColor3 = COLORS.border,
            BorderSizePixel = 0,
            BackgroundTransparency = 0.3,
            ZIndex = 14,
        })
        CreateLabel(info, {
            Parent = info,
            Text = string.format("%d games mapped\n%d IDs indexed\nUniversal aimbot built in", #GAMES, (function()
                local count = 0
                for _ in pairs(IndexById) do
                    count = count + 1
                end
                return count
            end)()),
            TextSize = 11,
            TextColor3 = COLORS.text,
            Position = UDim2.fromOffset(14, 90),
            Size = UDim2.new(1, -28, 0, 54),
            TextWrapped = true,
            TextYAlignment = Enum.TextYAlignment.Top,
            LineHeight = 1.25,
            ZIndex = 14,
        })
        CreateLabel(info, {
            Parent = info,
            Text = "Settings file",
            Font = FONT_MED,
            TextSize = 9,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(14, 164),
            Size = UDim2.new(1, -28, 0, 12),
            ZIndex = 14,
        })
        CreateLabel(info, {
            Parent = info,
            Text = CONFIG.SavePath,
            TextSize = 10,
            TextColor3 = COLORS.muted,
            Position = UDim2.fromOffset(14, 178),
            Size = UDim2.new(1, -28, 0, 14),
            ZIndex = 14,
            TextTruncate = Enum.TextTruncate.AtEnd,
        })
        CreateLabel(info, {
            Parent = info,
            Text = "Game scripts load through the shared loader URL. Re-execute the hub to apply updates or unload cleanly.",
            TextSize = 10,
            TextColor3 = COLORS.faint,
            Position = UDim2.fromOffset(14, 204),
            Size = UDim2.new(1, -28, 0, 64),
            TextWrapped = true,
            TextYAlignment = Enum.TextYAlignment.Top,
            ZIndex = 14,
        })

        -- HOME STATE --------------------------------------------------------
        local function updateHome()
            local cfg = State.cfg
            local entry = State.game
            local suffix = State.productName and ("  ·  " .. State.productName) or ""
            homeIds.Text = string.format("PlaceId %d  ·  UniverseId %d%s", game.PlaceId, game.GameId, suffix)
            if entry then
                homeName.Text = entry.name
                statusDot.BackgroundColor3 = COLORS.ok
                statusTitle.Text = "Mapped script ready"
                statusSub.Text = "Detected via " .. (State.detectReason or "PlaceId") .. ". Launch the dedicated script or tune the universal aimbot in Aimbot."
                actionBtn.Text = "Launch script"
                secondaryBtn.Text = "Aimbot settings"
            else
                homeName.Text = "Unmapped experience"
                local armed = cfg.universalFallback and cfg.aim.enabled
                statusDot.BackgroundColor3 = armed and COLORS.warn or COLORS.error
                statusTitle.Text = armed and "Universal fallback armed" or "Fallback disabled"
                if armed then
                    local key = cfg.aim.key
                    local how
                    if cfg.aim.mode == "Always" then
                        how = "always on — no key needed"
                    elseif cfg.aim.mode == "Toggle" then
                        how = "press " .. key .. " to toggle"
                    else
                        how = "hold " .. key .. " to lock"
                    end
                    statusSub.Text = "No dedicated script for this experience. Universal aimbot: " .. how .. ". Tune FOV, smoothing and target part in Aimbot."
                else
                    statusSub.Text = "No dedicated script for this experience and the universal aimbot is off. Turn it on in Aimbot or pick a mapped game from Games."
                end
                actionBtn.Text = "Enable fallback"
                secondaryBtn.Text = "Open games list"
            end
            tileFallback.Text = (cfg.universalFallback and cfg.aim.enabled) and "ARMED" or "OFF"
            for _, item in ipairs(rows) do
                item.badge.Visible = item.entry == entry
            end
            State.footerLeft.Text = string.format(
                "PlaceId %d  ·  %s  ·  aim %s",
                game.PlaceId,
                entry and entry.name or "universal fallback",
                cfg.aim.mode
            )
            if State.footerKey then
                State.footerKey.Text = cfg.menuKey .. "  ·  menu"
            end
        end
        State.updateHome = updateHome

        -- TAB + VISIBILITY WIRING -------------------------------------------
        ShowTab = function(key)
            if State.unloaded or not tabs[key] then
                return
            end
            State.currentTab = key
            for name, frame in pairs(tabs) do
                frame.Visible = (name == key)
            end
            for name, item in pairs(navItems) do
                local isActive = (name == key)
                item.button.BackgroundColor3 = COLORS.panel2
                item.button.BackgroundTransparency = isActive and 0 or 1
                item.button.TextColor3 = isActive and COLORS.text or COLORS.muted
                item.bar.Visible = isActive
            end
        end

        SetMenuVisible = function(visible)
            visible = visible and true or false
            if State.menuVisible == visible then
                return
            end
            State.menuVisible = visible
            window.Visible = visible
            pill.Visible = not visible
            if visible then
                RefreshWidgets()
                if State.updateHome then
                    State.updateHome()
                end
            end
        end
    end

    BuildUI()
    ShowTab("home")
    RefreshWidgets()
    if State.updateHome then
        State.updateHome()
    end

    -- =====================================================================
    -- 10. INPUT + KEY BINDING
    -- =====================================================================
    local function keyNameOf(input)
        if input.UserInputType ~= Enum.UserInputType.Keyboard then
            return nil
        end
        local ok, name = pcall(function()
            return input.KeyCode.Name
        end)
        if ok and type(name) == "string" and name ~= "Unknown" then
            return name
        end
        return nil
    end

    track(UserInputService.InputBegan:Connect(function(input, gameProcessed)
        if State.unloaded then
            return
        end
        local keyName = keyNameOf(input)
        if State.binding then
            if keyName then
                local binding = State.binding
                State.binding = nil
                if keyName == "Escape" or keyName == "Backspace" then
                    binding.button.Text = binding.initialText
                    if binding.onCancel then
                        binding.onCancel()
                    end
                else
                    binding.onPicked(keyName)
                    Notify("Bound to " .. keyName, "ok")
                end
            end
            return
        end
        if not keyName or gameProcessed then
            return
        end
        local cfg = State.cfg
        if keyName == cfg.menuKey then
            SetMenuVisible(not State.menuVisible)
            return
        end
        if keyName == cfg.aim.key and cfg.aim.enabled then
            if cfg.aim.mode == "Toggle" then
                Aim.toggled = not Aim.toggled
                Notify("Aimbot " .. (Aim.toggled and "enabled" or "disabled"), Aim.toggled and "ok" or "info")
            elseif cfg.aim.mode == "Hold" then
                Aim.held = true
            end
        end
    end))

    track(UserInputService.InputEnded:Connect(function(input)
        if State.unloaded then
            return
        end
        local keyName = keyNameOf(input)
        if keyName and keyName == State.cfg.aim.key then
            Aim.held = false
        end
    end))

    track(UserInputService.WindowFocusReleased:Connect(function()
        Aim.held = false
    end))

    -- =====================================================================
    -- 11. DETECTION + AUTO LAUNCH
    -- =====================================================================
    scheduleAutoLaunch = function()
        if State.autoHandled or State.unloaded then
            return
        end
        local entry = State.game
        if not entry or not State.cfg.autoLaunch then
            return
        end
        State.autoHandled = true
        task.delay(0.8, function()
            if State.unloaded then
                return
            end
            if State.game == entry and State.cfg.autoLaunch and not State.launched then
                LaunchGame(entry, false)
            end
        end)
    end

    local function runDetection()
        local entry, reason = detectById()
        if entry then
            State.game = entry
            State.detectReason = reason
            if State.updateHome then
                State.updateHome()
            end
            scheduleAutoLaunch()
            return
        end
        if State.updateHome then
            State.updateHome()
        end
        task.spawn(function()
            local name = fetchProductName()
            if State.unloaded then
                return
            end
            if name then
                State.productName = name
                local byName, score = matchGameByName(name)
                if byName and score >= 2 then
                    State.game = byName
                    State.detectReason = 'product name "' .. name .. '"'
                end
                if State.updateHome then
                    State.updateHome()
                end
            end
            if State.game then
                scheduleAutoLaunch()
            else
                local cfg = State.cfg
                if cfg.universalFallback and cfg.aim.enabled then
                    local how
                    if cfg.aim.mode == "Always" then
                        how = "always on"
                    elseif cfg.aim.mode == "Toggle" then
                        how = "toggle with " .. cfg.aim.key
                    else
                        how = "hold " .. cfg.aim.key
                    end
                    Notify("Unmapped game — universal aimbot ready (" .. how .. ")", "ok")
                end
            end
        end)
    end

    -- =====================================================================
    -- 12. UNLOAD + PUBLIC HANDLE
    -- =====================================================================
    local hub
    local function Unload()
        if State.unloaded then
            return
        end
        State.unloaded = true
        Aim.silentActive = false
        Aim.held = false
        Aim.toggled = false
        pcall(saveSettings)
        pcall(function()
            RunService:UnbindFromRenderStep(Aim.renderName)
        end)
        pcall(Aim.RemoveHook)
        for _, conn in ipairs(State.connections) do
            pcall(function()
                conn:Disconnect()
            end)
        end
        State.connections = {}
        State.binding = nil
        if State.screenGui then
            pcall(function()
                State.screenGui:Destroy()
            end)
            State.screenGui = nil
        end
        if env.AurionHub == hub then
            env.AurionHub = nil
        end
    end

    hub = {
        Version = CONFIG.Version,
        Unload = Unload,
        Launch = function(slug)
            return LaunchGame(slug or State.game, true)
        end,
        IsFallbackActive = function()
            return State.game == nil and State.cfg.universalFallback and State.cfg.aim.enabled
        end,
        GetState = function()
            return State
        end,
    }
    env.AurionHub = hub

    runDetection()
end

boot()
