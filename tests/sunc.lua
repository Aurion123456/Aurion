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
end
