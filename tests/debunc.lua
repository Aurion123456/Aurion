-- debUNC bootstrap (sent by tools/auto_debunc.py through the module TCP bridge).
-- Surfaces fetch/load errors instead of failing silently inside loadstring.
print("[RUN] debUNC bootstrap: fetching suite")
local ok, err = pcall(function()
    local source = game:HttpGet("https://github.com/alyssagithub/debUNC/raw/main/debUNC.luau")
    if type(source) ~= "string" or #source == 0 then
        error("empty script body from debUNC")
    end
    local chunk, compileErr = loadstring(source)
    if not chunk then
        error("loadstring failed: " .. tostring(compileErr))
    end
    chunk()
end)
if not ok then
    warn("[RUN] debUNC failed: " .. tostring(err))
    print("[RUN] debUNC failed: " .. tostring(err))
end
