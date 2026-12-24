-- sUNC bootstrap (sent by tools/auto_sunc.py through the module TCP bridge).
-- Keeps the config sUNC expects while surfacing fetch/load errors that used to
-- die silently inside loadstring.
getgenv().sUNCDebug = {
    ["printcheckpoints"] = false,
    ["delaybetweentests"] = 0,
    ["printtesttimetaken"] = false,
}

print("[RUN] sUNC bootstrap: fetching suite")
local ok, err = pcall(function()
    local source = game:HttpGet("https://script.sunc.io/")
    if type(source) ~= "string" or #source == 0 then
        error("empty script body from script.sunc.io")
    end
    local chunk, compileErr = loadstring(source)
    if not chunk then
        error("loadstring failed: " .. tostring(compileErr))
    end
    chunk()
end)
if not ok then
    warn("[RUN] sUNC failed: " .. tostring(err))
    print("[RUN] sUNC failed: " .. tostring(err))
    return
end

-- sUNC v2 displays the signed r.sunc.su link only in CoreGui; the console
-- summary has no link. Surface it in the player log so the runner can capture
-- and verify the server-signed result instead of accepting a reposted scrap.
local link
for _ = 1, 40 do
    local readOk, gui = pcall(function()
        return game:GetService("CoreGui"):FindFirstChild("sUNC_melon_result")
    end)
    if readOk and gui then
        local textbox = gui:FindFirstChild("link_textbox", true)
        if textbox and type(textbox.Text) == "string" and #textbox.Text > 0 then
            link = textbox.Text
            break
        end
    end
    task.wait(0.25)
end
if link then
    if not link:match("^https?://") then
        link = "https://" .. link
    end
    print("[RUN] sUNC result link: " .. link)
else
    print("[RUN] sUNC result link: MISSING (CoreGui result screen not found or melon failed)")
end
