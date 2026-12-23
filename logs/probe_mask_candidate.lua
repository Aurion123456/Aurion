print("[P2] start")

local function cg()
    local ok, res = pcall(function() return game:GetService("CoreGui") end)
    return ok and res ~= nil and "yes" or (ok and "no" or ("err:" .. tostring(res)))
end

local function player()
    local ok, res = pcall(function() return Instance.new("Player") end)
    if ok then pcall(function() res:Destroy() end) end
    return ok and "YES" or ("NO:" .. tostring(res))
end

local function test(id, mask, tag)
    setthreadidentity(id, mask)
    print(string.format("[P2] %s id=%d mask=%s cg=%s player=%s", tag, id, mask or "default", cg(), player()))
end

test(6, "0x700000000200000B", "high+bit25")
test(6, "0x700000000200000B", "high+bit25-again")
test(6, "0x0200000B", "low+bit25")
test(6, nil, "default6")
test(2, nil, "default2")
test(8, nil, "default8")
setthreadidentity(8)
print("[P2] done")
print("SUNCIO-DONE")
